// review_signals.cpp — Review signals for a change: both texts diffed by line and scanned once into code, comments
// and string literals, their functions parsed and paired by scope and name, and checks over what the change added

#include "pch.h"
#include "review_signals.h"
#include "cpp_index.h"
#include "diff.h"

namespace review
{
	std::string_view kind_name(const signal_kind k)
	{
		switch (k)
		{
		case signal_kind::complexity_up: return "complexity_up";
		case signal_kind::complex_function: return "complex_function";
		case signal_kind::long_function: return "long_function";
		case signal_kind::deep_nesting: return "deep_nesting";
		case signal_kind::hollowed_body: return "hollowed_body";
		case signal_kind::assertions_removed: return "assertions_removed";
		case signal_kind::test_skipped: return "test_skipped";
		case signal_kind::matcher_loosened: return "matcher_loosened";
		case signal_kind::expectation_edited: return "expectation_edited";
		case signal_kind::test_special_case: return "test_special_case";
		case signal_kind::assertion_free_test: return "assertion_free_test";
		case signal_kind::mock_heavy_test: return "mock_heavy_test";
		case signal_kind::test_deleted: return "test_deleted";
		case signal_kind::error_swallowed: return "error_swallowed";
		case signal_kind::suppression_added: return "suppression_added";
		case signal_kind::stub_added: return "stub_added";
		case signal_kind::todo_added: return "todo_added";
		case signal_kind::secret_added: return "secret_added";
		case signal_kind::hardcoded_value: return "hardcoded_value";
		case signal_kind::narration_comments: return "narration_comments";
		case signal_kind::naming_drift: return "naming_drift";
		case signal_kind::import_unresolved: return "import_unresolved";
		case signal_kind::code_copied: return "code_copied";
		case signal_kind::code_moved: return "code_moved";
		case signal_kind::untested_change: return "untested_change";
		case signal_kind::large_change: return "large_change";
		case signal_kind::dependency_added: return "dependency_added";
		case signal_kind::dependency_unverified: return "dependency_unverified";
		}
		return "unknown";
	}

	std::string_view why(const signal_kind k)
	{
		switch (k)
		{
		case signal_kind::complexity_up: return "more paths through it to read and to test";
		case signal_kind::complex_function: return "too many paths through it to read or test with confidence";
		case signal_kind::long_function: return "does more than can be checked at a glance";
		case signal_kind::deep_nesting: return "a branch this deep is easy to misread";
		case signal_kind::hollowed_body: return "what it did may be gone, with nothing failing to say so";
		case signal_kind::assertions_removed: return "the tests now check less than they did";
		case signal_kind::test_skipped: return "a skipped test guards nothing";
		case signal_kind::matcher_loosened: return "the test now passes for more than it should";
		case signal_kind::expectation_edited: return "was the test bent to fit the code?";
		case signal_kind::test_special_case: return "code that knows it is under test passes the test, not the job";
		case signal_kind::assertion_free_test: return "a test that asserts nothing fails for nothing";
		case signal_kind::mock_heavy_test: return "it tests its mocks more than the code";
		case signal_kind::test_deleted: return "what it checked is now unchecked";
		case signal_kind::error_swallowed: return "a failure here will pass in silence";
		case signal_kind::suppression_added: return "a warning silenced rather than answered";
		case signal_kind::stub_added: return "unfinished: it does not do what its name says";
		case signal_kind::todo_added: return "work left for later";
		case signal_kind::secret_added: return "a secret in the code is a secret shared";
		case signal_kind::hardcoded_value: return "a value that differs between machines belongs in configuration";
		case signal_kind::narration_comments: return "comments that repeat the code age badly";
		case signal_kind::naming_drift: return "names in another style than the file's";
		case signal_kind::import_unresolved: return "it names a file that is not there";
		case signal_kind::code_copied: return "two copies to keep in step";
		case signal_kind::code_moved: return "moved, so the old place's callers may be stale";
		case signal_kind::untested_change: return "no test names it, so nothing checks the change";
		case signal_kind::large_change: return "too much to review in one reading";
		case signal_kind::dependency_added: return "new code from outside, with its own risks";
		case signal_kind::dependency_unverified: return "the registry cannot vouch for it";
		}
		return {};
	}

	std::string message_line(const signal& s)
	{
		const auto* label = s.severity == level::warning   ? "Needs eyes"
		                    : s.severity == level::caution ? "Worth a look"
		                                                   : "Note";
		const auto reason = why(s.kind);
		return reason.empty() ? std::format("{}: {}", label, s.message)
		                      : std::format("{}: {} \xE2\x80\x94 {}", label, s.message, reason);
	}

	namespace
	{
		constexpr auto npos = std::string_view::npos;

		constexpr bool is_digit(const char c)
		{
			return c >= '0' && c <= '9';
		}

		constexpr bool is_upper(const char c)
		{
			return c >= 'A' && c <= 'Z';
		}

		constexpr bool is_lower(const char c)
		{
			return c >= 'a' && c <= 'z';
		}

		constexpr bool is_alpha(const char c)
		{
			return is_upper(c) || is_lower(c);
		}

		constexpr bool is_alnum(const char c)
		{
			return is_alpha(c) || is_digit(c);
		}

		// Bytes of a UTF-8 sequence belong to an identifier, as everywhere else in the editor
		constexpr bool is_ident_char(const char c)
		{
			return is_alnum(c) || c == '_' || static_cast<unsigned char>(c) >= 0x80;
		}

		constexpr bool is_space(const char c)
		{
			return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f' || c == '\v';
		}

		constexpr char lower_of(const char c)
		{
			return is_upper(c) ? static_cast<char>(c - 'A' + 'a') : c;
		}

		std::string_view trim(std::string_view s)
		{
			while (!s.empty() && is_space(s.front())) s.remove_prefix(1);
			while (!s.empty() && is_space(s.back())) s.remove_suffix(1);
			return s;
		}

		// Where needle, written in lower case, occurs in text whatever its case
		size_t ifind(const std::string_view text, const std::string_view needle, const size_t from = 0)
		{
			if (needle.empty() || text.size() < needle.size()) return npos;
			for (size_t i = from; i + needle.size() <= text.size(); ++i)
			{
				size_t k = 0;
				while (k < needle.size() && lower_of(text[i + k]) == needle[k]) ++k;
				if (k == needle.size()) return i;
			}
			return npos;
		}

		bool istarts_with(const std::string_view text, const std::string_view lower_prefix)
		{
			return text.size() >= lower_prefix.size() && ifind(text.substr(0, lower_prefix.size()), lower_prefix) == 0;
		}

		bool iends_with(const std::string_view text, const std::string_view lower_suffix)
		{
			return text.size() >= lower_suffix.size() &&
			       ifind(text.substr(text.size() - lower_suffix.size()), lower_suffix) == 0;
		}

		// A pattern starting with an identifier character must not continue one, so xit( is not found in exit(
		size_t find_token(const std::string_view text, const std::string_view pattern, const size_t from = 0)
		{
			for (auto at = text.find(pattern, from); at != npos; at = text.find(pattern, at + 1))
				if (!is_ident_char(pattern.front()) || at == 0 || !is_ident_char(text[at - 1])) return at;
			return npos;
		}

		size_t find_word(const std::string_view text, const std::string_view word, const size_t from = 0)
		{
			for (auto at = find_token(text, word, from); at != npos; at = find_token(text, word, at + 1))
				if (at + word.size() >= text.size() || !is_ident_char(text[at + word.size()])) return at;
			return npos;
		}

		bool ends_with_word(const std::string_view text, const std::string_view word)
		{
			return text.ends_with(word) &&
			       (text.size() == word.size() || !is_ident_char(text[text.size() - word.size() - 1]));
		}

		// whole_word keeps a pattern ending in a letter from matching a longer name, as jest.mock would jest.mocked
		int count_tokens(const std::string_view code, const std::span<const std::string_view> patterns,
		                 const bool whole_word)
		{
			auto count = 0;
			for (const auto p : patterns)
			{
				for (auto at = find_token(code, p); at != npos; at = find_token(code, p, at + p.size()))
				{
					const auto end = at + p.size();
					if (whole_word && is_alnum(p.back()) && end < code.size() && is_alpha(code[end])) continue;
					++count;
				}
			}
			return count;
		}

		std::string_view first_token(const std::string_view code, const std::span<const std::string_view> patterns)
		{
			for (const auto p : patterns)
				if (find_token(code, p) != npos) return p;
			return {};
		}

		// Trimmed, white space run together, and cut to max_bytes at a character boundary
		std::string clip(const std::string_view text, const size_t max_bytes = 120)
		{
			std::string out;
			auto space = false;
			for (const auto c : trim(text))
			{
				if (is_space(c))
				{
					space = true;
					continue;
				}
				if (space) out += ' ';
				space = false;
				out += c;
			}
			if (out.size() > max_bytes)
			{
				auto cut = max_bytes;
				while (cut > 0 && (static_cast<unsigned char>(out[cut]) & 0xC0) == 0x80) --cut;
				out.resize(cut);
			}
			return out;
		}

		std::string_view file_name_of(const std::string_view path)
		{
			const auto sep = path.find_last_of("/\\");
			return sep == npos ? path : path.substr(sep + 1);
		}

		// "1 assertion", "3 assertions"
		std::string counted(const size_t n, const std::string_view noun)
		{
			return std::format("{} {}{}", n, noun, n == 1 ? "" : "s");
		}

		std::string_view folder_of(const std::string_view path)
		{
			const auto sep = path.find_last_of("/\\");
			return sep == npos ? std::string_view{} : path.substr(0, sep);
		}

		std::string_view extension_of(const std::string_view name)
		{
			const auto dot = name.rfind('.');
			return dot == npos ? std::string_view{} : name.substr(dot + 1);
		}

		// The app's rule for a test file, with a tests/ or test/ folder at the root counted as well
		bool looks_like_test(const std::string_view path)
		{
			const auto name = file_name_of(path);
			return ifind(name, "test") != npos || ifind(path, "/tests/") != npos || ifind(path, "/test/") != npos ||
			       istarts_with(path, "tests/") || istarts_with(path, "test/") || ifind(name, "_spec.") != npos ||
			       ifind(name, ".spec.") != npos;
		}

		// How a file writes comments and string literals
		enum class dialect : uint8_t
		{
			plain,
			c_like, // Go, Java, Kotlin, Swift, CSS and the rest with C's comments
			cpp,
			csharp,
			rust,
			js,
			python,
			hash, // shell, PowerShell, YAML, TOML, CMake: # comments
		};

		struct file_kind
		{
			code::source_lang lang = code::source_lang::none;
			dialect dia = dialect::plain;
			bool code = false; // a program rather than data or prose
		};

		file_kind kind_of(const std::string_view path)
		{
			file_kind k;
			k.lang = code::language_of(path);
			k.code = true;
			switch (k.lang)
			{
			case code::source_lang::cpp: k.dia = dialect::cpp; return k;
			case code::source_lang::rust: k.dia = dialect::rust; return k;
			case code::source_lang::csharp: k.dia = dialect::csharp; return k;
			case code::source_lang::typescript: k.dia = dialect::js; return k;
			case code::source_lang::python: k.dia = dialect::python; return k;
			default: break;
			}

			static constexpr std::array<std::string_view, 16> c_code = {"go",     "java",  "kt",   "kts",
			                                                            "swift",  "scala", "dart", "groovy",
			                                                            "gradle", "php",   "zig",  "hlsl",
			                                                            "hlsli",  "glsl",  "vert", "frag"};
			static constexpr std::array<std::string_view, 6> c_data = {"css",   "scss",  "less",
			                                                           "proto", "jsonc", "json5"};
			static constexpr std::array<std::string_view, 8> hash_code = {"sh",  "bash", "zsh", "fish",
			                                                              "ps1", "psm1", "rb",  "pl"};
			static constexpr std::array<std::string_view, 17> hash_data = {"psd1",          "yaml",        "yml",
			                                                               "toml",          "cmake",       "conf",
			                                                               "cfg",           "ini",         "properties",
			                                                               "env",           "mk",          "tf",
			                                                               "nix",           "dockerfile",  "gitignore",
			                                                               "gitattributes", "editorconfig"};

			const auto name = file_name_of(path);
			const auto ext = extension_of(name);
			const auto in = [&](const auto& list)
			{
				return std::ranges::any_of(list, [&](const std::string_view e) { return core::icmp(ext, e) == 0; });
			};
			k.code = code::is_code_category(code::classify_file(name));
			if (in(c_code))
			{
				k.dia = dialect::c_like;
				k.code = true;
			}
			else if (in(c_data)) k.dia = dialect::c_like;
			else if (in(hash_code))
			{
				k.dia = dialect::hash;
				k.code = true;
			}
			else if (in(hash_data) || core::icmp(name, "CMakeLists.txt") == 0 || core::icmp(name, "Makefile") == 0 ||
			         core::icmp(name, "Dockerfile") == 0 || name.starts_with(".env"))
				k.dia = dialect::hash;
			return k;
		}

		namespace line_flag
		{
			constexpr uint8_t code = 1; // something besides white space and comments
			constexpr uint8_t comment = 2;
			constexpr uint8_t doc = 4; // a documentation comment: ///, //!, /** */
		}

		struct piece
		{
			uint32_t line = 0;
			uint32_t begin = 0; // byte offset in the text
			uint32_t length = 0;
		};

		// A text cut into lines, with what is comment and what is inside a string literal found once
		struct scanned
		{
			std::string_view text;
			std::vector<std::string_view> lines; // without their line endings
			std::string code;                    // the text with comments and the insides of string literals blanked
			std::vector<uint8_t> flags;          // line_flag, per line
			std::vector<piece> comments;         // in text order, a piece per line
			std::vector<piece> strings;          // the insides of string literals, likewise

			[[nodiscard]] size_t size() const { return lines.size(); }
			[[nodiscard]] bool has(const size_t line, const uint8_t flag) const { return (flags[line] & flag) != 0; }
			[[nodiscard]] std::string_view text_of(const piece& p) const { return text.substr(p.begin, p.length); }

			[[nodiscard]] size_t offset(const size_t line) const
			{
				return static_cast<size_t>(lines[line].data() - text.data());
			}

			[[nodiscard]] std::string_view code_line(const size_t line) const
			{
				return std::string_view(code).substr(offset(line), lines[line].size());
			}

			[[nodiscard]] int line_at(const size_t off) const
			{
				const auto it = std::ranges::upper_bound(lines, off, {}, [this](const std::string_view l)
				{ return static_cast<size_t>(l.data() - text.data()); });
				return std::max(0, static_cast<int>(it - lines.begin()) - 1);
			}
		};

		std::span<const piece> pieces_on(const std::vector<piece>& pieces, const size_t line)
		{
			const auto ln = static_cast<uint32_t>(line);
			const auto lo = std::ranges::lower_bound(pieces, ln, {}, &piece::line);
			const auto hi = std::find_if(lo, pieces.end(), [ln](const piece& p) { return p.line != ln; });
			return std::span(pieces).subspan(static_cast<size_t>(lo - pieces.begin()), static_cast<size_t>(hi - lo));
		}

		std::vector<std::string_view> split_lines(const std::string_view text)
		{
			std::vector<std::string_view> lines;
			if (text.empty()) return lines;
			lines.reserve(static_cast<size_t>(std::ranges::count(text, '\n')) + 1);
			size_t pos = text.starts_with("\xEF\xBB\xBF") ? 3 : 0;
			while (pos < text.size())
			{
				const auto nl = text.find('\n', pos);
				auto line = text.substr(pos, nl == npos ? npos : nl - pos);
				if (line.ends_with('\r')) line.remove_suffix(1);
				lines.push_back(line);
				if (nl == npos) break;
				pos = nl + 1;
			}
			return lines;
		}

		enum class quote_kind : uint8_t
		{
			plain,    // backslash escapes; ends with its line unless the language lets it run on
			verbatim, // C#'s @"...", where "" is a quote
			raw_cpp,  // R"delim(...)delim"
			raw_rust, // r#"..."#
			triple,   // """...""" and '''...''', of count quotes
			backtick, // JavaScript's template literals and Go's raw strings
		};

		struct scan_state
		{
			bool in_comment = false;
			bool in_string = false;
			bool doc = false;
			quote_kind kind = quote_kind::plain;
			char quote = '"';
			int count = 0; // a Rust comment's nesting, a raw string's #s, a triple quote's length
			std::string_view delim;
		};

		bool slash_comments(const dialect d)
		{
			return d == dialect::c_like || d == dialect::cpp || d == dialect::csharp || d == dialect::rust ||
			       d == dialect::js;
		}

		// How many bytes open a string literal at j, 0 where none does, with what will close it in st
		size_t open_string(const std::string_view line, const size_t j, const dialect d, scan_state& st)
		{
			const auto c = line[j];
			size_t run = 0;
			while (j + run < line.size() && line[j + run] == c) ++run;
			st.kind = quote_kind::plain;
			st.quote = c;
			switch (d)
			{
			case dialect::cpp:
				if (c == '"')
				{
					auto k = j;
					while (k > 0 && is_ident_char(line[k - 1])) --k;
					const auto prefix = line.substr(k, j - k);
					if (prefix == "R" || prefix == "u8R" || prefix == "uR" || prefix == "UR" || prefix == "LR")
					{
						if (const auto paren = line.find('(', j + 1); paren != npos && paren - j <= 17)
						{
							st.kind = quote_kind::raw_cpp;
							st.delim = line.substr(j + 1, paren - j - 1);
							return paren - j + 1;
						}
					}
					return 1;
				}
				if (c == '\'')
				{
					// A digit separator, as in 1'000, rather than a character literal
					auto k = j;
					while (k > 0 && is_ident_char(line[k - 1])) --k;
					return k < j && is_digit(line[k]) ? 0 : 1;
				}
				return 0;
			case dialect::csharp:
				if (c == '"')
				{
					if (run >= 3)
					{
						st.kind = quote_kind::triple;
						st.count = static_cast<int>(run);
						return run;
					}
					if (j > 0 && (line[j - 1] == '@' || (line[j - 1] == '$' && j > 1 && line[j - 2] == '@')))
						st.kind = quote_kind::verbatim;
					return 1;
				}
				return c == '\'' ? 1 : 0;
			case dialect::rust:
				if (c == '"')
				{
					auto k = j;
					while (k > 0 && line[k - 1] == '#') --k;
					if (k > 0 && line[k - 1] == 'r' && (k == 1 || !is_ident_char(line[k - 2]) || line[k - 2] == 'b'))
					{
						st.kind = quote_kind::raw_rust;
						st.count = static_cast<int>(j - k);
					}
					return 1;
				}
				if (c == '\'')
				{
					// A character literal rather than a lifetime or a label
					if (j + 1 < line.size() && line[j + 1] == '\\') return 1;
					auto k = j + 2;
					while (k < line.size() && (static_cast<unsigned char>(line[k]) & 0xC0) == 0x80) ++k;
					return k < line.size() && line[k] == '\'' ? 1 : 0;
				}
				return 0;
			case dialect::js:
				if (c == '`')
				{
					st.kind = quote_kind::backtick;
					return 1;
				}
				return c == '"' || c == '\'' ? 1 : 0;
			case dialect::python:
				if (c != '"' && c != '\'') return 0;
				if (run >= 3)
				{
					st.kind = quote_kind::triple;
					st.count = 3;
					return 3;
				}
				return 1;
			case dialect::c_like:
				if (c == '`')
				{
					st.kind = quote_kind::backtick;
					return 1;
				}
				if (c == '"' && run >= 3)
				{
					st.kind = quote_kind::triple;
					st.count = 3;
					return 3;
				}
				return c == '"' || c == '\'' ? 1 : 0;
			case dialect::hash: return c == '"' || c == '\'' ? 1 : 0;
			case dialect::plain: return c == '"' ? 1 : 0;
			}
			return 0;
		}

		// Where the literal st describes closes on line, from k: the closing delimiter and its length
		std::pair<size_t, size_t> string_end(const std::string_view line, size_t k, const scan_state& st,
		                                     const dialect d)
		{
			const auto n = line.size();
			switch (st.kind)
			{
			case quote_kind::plain:
			case quote_kind::backtick:
			{
				const auto q = st.kind == quote_kind::backtick ? '`' : st.quote;
				while (k < n)
				{
					if (line[k] == '\\') k += 2;
					else if (line[k] == q) return {k, 1};
					else ++k;
				}
				return {npos, 0};
			}
			case quote_kind::verbatim:
				while (k < n)
				{
					if (line[k] != '"') ++k;
					else if (k + 1 < n && line[k + 1] == '"') k += 2;
					else return {k, 1};
				}
				return {npos, 0};
			case quote_kind::raw_cpp:
				for (auto p = line.find(')', k); p != npos; p = line.find(')', p + 1))
				{
					const auto after = p + 1 + st.delim.size();
					if (after < n && line[after] == '"' && line.substr(p + 1, st.delim.size()) == st.delim)
						return {p, st.delim.size() + 2};
				}
				return {npos, 0};
			case quote_kind::raw_rust:
				for (auto p = line.find('"', k); p != npos; p = line.find('"', p + 1))
				{
					size_t hashes = 0;
					while (hashes < static_cast<size_t>(st.count) && p + 1 + hashes < n && line[p + 1 + hashes] == '#')
						++hashes;
					if (hashes == static_cast<size_t>(st.count)) return {p, hashes + 1};
				}
				return {npos, 0};
			case quote_kind::triple:
			{
				const auto len = static_cast<size_t>(st.count);
				while (k < n)
				{
					if (d == dialect::python && line[k] == '\\')
					{
						k += 2;
						continue;
					}
					if (line[k] != st.quote)
					{
						++k;
						continue;
					}
					size_t run = 0;
					while (k + run < n && line[k + run] == st.quote) ++run;
					if (run >= len) return {k + run - len, len};
					k += run;
				}
				return {npos, 0};
			}
			}
			return {npos, 0};
		}

		void scan_line(scanned& s, const size_t li, const dialect d, scan_state& st)
		{
			const auto line = s.lines[li];
			const auto base = s.offset(li);
			const auto n = line.size();
			uint8_t flags = 0;
			const auto blank = [&](const size_t from, const size_t to)
			{
				std::fill_n(s.code.begin() + static_cast<std::ptrdiff_t>(base + from), to - from, ' ');
			};
			const auto add_comment = [&](const size_t from, const size_t to)
			{
				if (to <= from) return;
				s.comments.push_back(
					{static_cast<uint32_t>(li), static_cast<uint32_t>(base + from), static_cast<uint32_t>(to - from)});
				blank(from, to);
				flags = static_cast<uint8_t>(flags | line_flag::comment | (st.doc ? line_flag::doc : 0));
			};
			const auto add_content = [&](const size_t from, const size_t to)
			{
				if (to <= from) return;
				s.strings.push_back(
					{static_cast<uint32_t>(li), static_cast<uint32_t>(base + from), static_cast<uint32_t>(to - from)});
				blank(from, to);
			};
			const auto run_comment = [&](const size_t from, size_t k)
			{
				while (k < n)
				{
					if (d == dialect::rust && line[k] == '/' && k + 1 < n && line[k + 1] == '*')
					{
						++st.count;
						k += 2;
					}
					else if (line[k] == '*' && k + 1 < n && line[k + 1] == '/')
					{
						k += 2;
						if (--st.count == 0)
						{
							st.in_comment = false;
							break;
						}
					}
					else ++k;
				}
				add_comment(from, k);
				if (!st.in_comment) st.doc = false;
				return k;
			};
			const auto run_string = [&](const size_t k)
			{
				const auto [end, closing] = string_end(line, k, st, d);
				if (end == npos)
				{
					add_content(k, n);
					if (st.kind == quote_kind::plain && d != dialect::rust) st.in_string = false;
					return n;
				}
				add_content(k, end);
				st.in_string = false;
				return end + closing;
			};

			size_t j = 0;
			if (st.in_comment) j = run_comment(0, 0);
			else if (st.in_string) j = run_string(0);
			while (j < n)
			{
				const auto c = line[j];
				const auto slash = slash_comments(d) && c == '/' && j + 1 < n;
				if (slash && line[j + 1] == '/')
				{
					st.doc = j + 2 < n &&
					         (line[j + 2] == '!' || (line[j + 2] == '/' && (j + 3 >= n || line[j + 3] != '/')));
					add_comment(j, n);
					st.doc = false;
					break;
				}
				if (slash && line[j + 1] == '*')
				{
					st.in_comment = true;
					st.count = 1;
					st.doc = j + 2 < n &&
					         (line[j + 2] == '!' || (line[j + 2] == '*' && (j + 3 >= n || line[j + 3] != '/')));
					j = run_comment(j, j + 2);
					continue;
				}
				if (c == '#' && (d == dialect::python ||
				                 (d == dialect::hash && (j == 0 || is_space(line[j - 1]) || line[j - 1] == ';'))))
				{
					add_comment(j, n);
					break;
				}
				if (const auto opening = open_string(line, j, d, st); opening > 0)
				{
					st.in_string = true;
					j = run_string(j + opening);
					continue;
				}
				++j;
			}
			if (std::ranges::any_of(s.code_line(li), [](const char ch) { return !is_space(ch); }))
				flags = static_cast<uint8_t>(flags | line_flag::code);
			s.flags[li] = flags;
		}

		scanned scan(const std::string_view text, const dialect d)
		{
			scanned s;
			s.text = text;
			s.lines = split_lines(text);
			s.code.assign(text);
			s.flags.assign(s.lines.size(), 0);
			scan_state st;
			for (size_t li = 0; li < s.lines.size(); ++li) scan_line(s, li, d, st);
			return s;
		}

		size_t skip_space(const std::string_view code, size_t k)
		{
			while (k < code.size() && is_space(code[k])) ++k;
			return k;
		}

		// The bracket closing the one at open, in code whose comments and literals are blank; npos if not by limit
		size_t match_bracket(const std::string_view code, const size_t open, const size_t limit = npos)
		{
			const auto o = code[open];
			const auto c = o == '(' ? ')' : o == '[' ? ']' : '}';
			auto depth = 0;
			const auto end = std::min(code.size(), limit);
			for (auto k = open; k < end; ++k)
			{
				if (code[k] == o) ++depth;
				else if (code[k] == c && --depth == 0) return k;
			}
			return npos;
		}

		// The bracket opening the one at close, no further back than floor
		size_t match_open(const std::string_view code, const size_t close, const size_t floor)
		{
			const auto c = code[close];
			const auto o = c == ')' ? '(' : c == ']' ? '[' : '{';
			auto depth = 0;
			for (auto k = close + 1; k-- > floor;)
			{
				if (code[k] == c) ++depth;
				else if (code[k] == o && --depth == 0) return k;
			}
			return npos;
		}

		int indent_of(const std::string_view line)
		{
			auto indent = 0;
			for (const auto c : line)
			{
				if (c == ' ') ++indent;
				else if (c == '\t') indent += 4;
				else break;
			}
			return indent;
		}

		// A run of rows that are not the same: the baseline lines it removes and the current lines it adds
		struct hunk
		{
			int base_first = 0;
			int base_last = -1;
			int cur_first = 0;
			int cur_last = -1;
		};

		struct line_changes
		{
			std::vector<uint8_t> added;   // per current line: added or changed
			std::vector<uint8_t> removed; // per baseline line: removed or changed
			std::vector<int> to_current;  // per baseline line: the current line in its place
			std::vector<hunk> hunks;
			int added_count = 0;
			int removed_count = 0;
		};

		line_changes compare_lines(const std::vector<std::string_view>& base, const std::vector<std::string_view>& cur)
		{
			line_changes lc;
			lc.added.assign(cur.size(), 0);
			lc.removed.assign(base.size(), 0);
			lc.to_current.assign(base.size(), 0);
			if (base.empty() || cur.empty())
			{
				std::ranges::fill(lc.added, uint8_t{1});
				std::ranges::fill(lc.removed, uint8_t{1});
				lc.added_count = static_cast<int>(cur.size());
				lc.removed_count = static_cast<int>(base.size());
				if (!base.empty() || !cur.empty())
					lc.hunks.push_back({0, static_cast<int>(base.size()) - 1, 0, static_cast<int>(cur.size()) - 1});
				return lc;
			}

			// Lines are diffed by interned id, four bytes that fit std::string's small buffer, so none is copied
			cpp::name_table ids;
			const auto keys = [&ids](const std::vector<std::string_view>& lines)
			{
				std::vector<std::string> out;
				out.reserve(lines.size());
				for (const auto l : lines)
				{
					const auto bytes = std::bit_cast<std::array<char, sizeof(uint32_t)>>(ids.id(l));
					out.emplace_back(bytes.data(), bytes.size());
				}
				return out;
			};
			const auto left = keys(base);
			const auto right = keys(cur);
			const auto rows = diff::side_by_side(left, right);

			hunk h;
			auto open = false;
			for (const auto& r : rows)
			{
				if (r.kind == diff::row_kind::same)
				{
					if (open) lc.hunks.push_back(h);
					open = false;
					continue;
				}
				if (!open) h = {};
				open = true;
				if (r.left >= 0)
				{
					lc.removed[static_cast<size_t>(r.left)] = 1;
					++lc.removed_count;
					if (h.base_last < 0) h.base_first = r.left;
					h.base_last = r.left;
				}
				if (r.right >= 0)
				{
					lc.added[static_cast<size_t>(r.right)] = 1;
					++lc.added_count;
					if (h.cur_last < 0) h.cur_first = r.right;
					h.cur_last = r.right;
				}
			}
			if (open) lc.hunks.push_back(h);

			auto next = static_cast<int>(cur.size()) - 1;
			for (auto it = rows.rbegin(); it != rows.rend(); ++it)
			{
				if (it->right >= 0) next = it->right;
				if (it->left >= 0) lc.to_current[static_cast<size_t>(it->left)] = next;
			}
			return lc;
		}

		std::vector<std::pair<int, int>> runs_of(const std::vector<uint8_t>& mask)
		{
			std::vector<std::pair<int, int>> runs;
			for (size_t i = 0; i < mask.size(); ++i)
			{
				if (!mask[i]) continue;
				const auto first = i;
				while (i + 1 < mask.size() && mask[i + 1]) ++i;
				runs.emplace_back(static_cast<int>(first), static_cast<int>(i));
			}
			return runs;
		}

		std::vector<uint8_t> mask_of(const std::vector<std::pair<int, int>>& runs, const size_t size)
		{
			std::vector<uint8_t> mask(size, 0);
			for (const auto& [first, last] : runs)
				for (auto i = std::max(0, first); i <= last && static_cast<size_t>(i) < size; ++i)
					mask[static_cast<size_t>(i)] = 1;
			return mask;
		}

		// Markers an added line has that its hunk's removed lines lacked, so reformatting an old TODO adds none
		template <typename Marker, typename Report>
		void for_each_new_marker(const scanned& base, const scanned& cur, const line_changes& lc, Marker&& marker_of,
		                         Report&& report)
		{
			std::vector<std::pair<std::string_view, int>> before;
			for (const auto& h : lc.hunks)
			{
				before.clear();
				for (auto b = h.base_first; b <= h.base_last; ++b)
				{
					const std::string_view m = marker_of(base, static_cast<size_t>(b));
					if (m.empty()) continue;
					const auto it = std::ranges::find(before, m, &std::pair<std::string_view, int>::first);
					if (it == before.end()) before.emplace_back(m, 1);
					else ++it->second;
				}
				for (auto c = h.cur_first; c <= h.cur_last; ++c)
				{
					const std::string_view m = marker_of(cur, static_cast<size_t>(c));
					if (m.empty()) continue;
					const auto it = std::ranges::find(before, m, &std::pair<std::string_view, int>::first);
					if (it != before.end() && it->second > 0) --it->second;
					else report(static_cast<size_t>(c), m);
				}
			}
		}

		struct function_info
		{
			std::string name;
			std::string scope;
			int line = 0;
			int end_line = 0;
			int complexity = 0;
			int nesting = 0;
			bool body = false; // a definition rather than a declaration
		};

		int line_count(const function_info& f)
		{
			return f.end_line - f.line + 1;
		}

		constexpr std::array<std::string_view, 10> test_macros =
			{"TEST",      "TEST_F",           "TEST_P",   "TYPED_TEST",           "TYPED_TEST_P",
		     "TEST_CASE", "TEST_CASE_METHOD", "SCENARIO", "BOOST_AUTO_TEST_CASE", "BOOST_FIXTURE_TEST_CASE"};

		// TEST(Suite, Name) names its test Suite.Name, and TEST_CASE("adds", "[math]") adds.[math]
		std::string test_macro_name(const scanned& s, const size_t open, const size_t close)
		{
			std::string name;
			const auto add = [&](const size_t from, const size_t to)
			{
				auto arg = trim(s.text.substr(from, to - from));
				if (arg.size() >= 2 && arg.front() == '"' && arg.back() == '"') arg = arg.substr(1, arg.size() - 2);
				if (arg.empty()) return;
				if (!name.empty()) name += '.';
				name += arg;
			};
			auto depth = 0;
			auto arg = open + 1;
			for (auto k = open + 1; k < close; ++k)
			{
				const auto c = s.code[k];
				if (c == '(' || c == '[' || c == '{') ++depth;
				else if (c == ')' || c == ']' || c == '}') --depth;
				else if (c == ',' && depth == 0)
				{
					add(arg, k);
					arg = k + 1;
				}
			}
			add(arg, close);
			return name;
		}

		// Every function the parser finds, with properties that have bodies
		std::vector<function_info> functions_of(const scanned& s, const file_kind& kind)
		{
			std::vector<function_info> out;
			if (kind.lang == code::source_lang::none || s.size() == 0) return out;
			cpp::name_table names;
			for (const auto& sym : cpp::parse_declarations(s.text, 0, names, nullptr, nullptr, kind.lang))
			{
				const auto body = (sym.flags & cpp::symbol_flag::definition) != 0;
				const auto property = sym.kind == cpp::symbol_kind::property && body && sym.end_line > sym.line;
				if ((sym.kind != cpp::symbol_kind::function && !property) || sym.line >= s.size()) continue;
				function_info f;
				f.name = names.text(sym.name);
				f.scope = names.text(sym.scope);
				f.line = static_cast<int>(sym.line);
				f.end_line = static_cast<int>(std::clamp<size_t>(sym.end_line, sym.line, s.size() - 1));
				f.complexity = sym.complexity;
				f.nesting = sym.max_nesting;
				f.body = body;
				if (kind.dia == dialect::cpp && std::ranges::find(test_macros, f.name) != test_macros.end())
				{
					// Every TEST would otherwise share one name, and its tests pair up by position
					const auto paren = s.code_line(sym.line).find('(', sym.column);
					const auto open = s.offset(sym.line) + paren;
					if (const auto close = paren == npos ? npos : match_bracket(s.code, open, open + 2000);
					    close != npos)
						if (auto named = test_macro_name(s, open, close); !named.empty()) f.name = std::move(named);
				}
				out.push_back(std::move(f));
			}
			return out;
		}

		struct pairing
		{
			int base = -1;
			int cur = -1;
		};

		// Functions pair by scope and name; overloads by an identical declaration line first, then in order
		std::vector<pairing> pair_functions(const std::vector<function_info>& base, const scanned& base_text,
		                                    const std::vector<function_info>& cur, const scanned& cur_text)
		{
			const auto key = [](const function_info& f)
			{
				return f.scope + '\x1f' + f.name;
			};
			std::unordered_map<std::string, std::vector<int>> by_key;
			for (size_t b = 0; b < base.size(); ++b) by_key[key(base[b])].push_back(static_cast<int>(b));

			std::vector<uint8_t> used(base.size(), 0);
			std::vector<pairing> out;
			std::vector<std::pair<int, const std::vector<int>*>> pending;
			for (size_t c = 0; c < cur.size(); ++c)
			{
				const auto it = by_key.find(key(cur[c]));
				if (it == by_key.end())
				{
					out.push_back({-1, static_cast<int>(c)});
					continue;
				}
				const auto declared = trim(cur_text.lines[static_cast<size_t>(cur[c].line)]);
				const auto same = std::ranges::find_if(it->second, [&](const int b)
				{
					return !used[static_cast<size_t>(b)] &&
					       trim(base_text.lines[static_cast<size_t>(base[static_cast<size_t>(b)].line)]) == declared;
				});
				if (same == it->second.end())
				{
					pending.emplace_back(static_cast<int>(c), &it->second);
					continue;
				}
				used[static_cast<size_t>(*same)] = 1;
				out.push_back({*same, static_cast<int>(c)});
			}
			for (const auto& [c, candidates] : pending)
			{
				const auto free = std::ranges::find_if(*candidates,
				                                       [&](const int b) { return !used[static_cast<size_t>(b)]; });
				if (free != candidates->end()) used[static_cast<size_t>(*free)] = 1;
				out.push_back({free == candidates->end() ? -1 : *free, c});
			}
			for (size_t b = 0; b < base.size(); ++b)
				if (!used[b]) out.push_back({static_cast<int>(b), -1});
			return out;
		}

		// A value a stub returns: a literal, nothing, or the type's default
		bool is_trivial_value(std::string_view v)
		{
			static constexpr std::array<std::string_view, 27> values = {"nullptr",
			                                                            "NULL",
			                                                            "None",
			                                                            "null",
			                                                            "nil",
			                                                            "undefined",
			                                                            "default",
			                                                            "default!",
			                                                            "false",
			                                                            "true",
			                                                            "False",
			                                                            "True",
			                                                            "{}",
			                                                            "[]",
			                                                            "()",
			                                                            "Ok(())",
			                                                            "Default::default()",
			                                                            "std::nullopt",
			                                                            "nullopt",
			                                                            "String::new()",
			                                                            "Vec::new()",
			                                                            "Task.CompletedTask",
			                                                            "string.Empty",
			                                                            "String.Empty",
			                                                            "\"\"",
			                                                            "''",
			                                                            "NotImplemented"};
			v = trim(v);
			if (v.empty() || std::ranges::find(values, v) != values.end() || v.starts_with("default(")) return true;
			if (v.size() >= 6 && (v.starts_with("\"\"\"") || v.starts_with("'''")) && v.ends_with(v.substr(0, 3)))
				return true;
			size_t k = v.front() == '-' || v.front() == '+' ? 1 : 0;
			if (k < v.size() && is_digit(v[k]))
				return std::ranges::all_of(v.substr(k), [](const char c)
				{ return is_alnum(c) || c == '.' || c == '\'' || c == '_'; });
			const auto q = v.front();
			return v.size() >= 2 && (q == '"' || q == '\'') && v.back() == q &&
			       v.substr(1, v.size() - 2).find(q) == npos;
		}

		bool is_stub_statement(std::string_view st)
		{
			static constexpr std::array<std::string_view, 6> markers = {"todo!",
			                                                            "unimplemented!",
			                                                            "notimplementederror",
			                                                            "notimplementedexception",
			                                                            "not implemented",
			                                                            "not yet implemented"};
			st = trim(st);
			if (st.empty() || st == "pass" || st == "..." || st == "return") return true;
			if (st.starts_with("return") && st.size() > 6 && !is_ident_char(st[6]))
				return is_trivial_value(st.substr(6));
			if (is_trivial_value(st)) return true;
			return std::ranges::any_of(markers, [&](const std::string_view m) { return ifind(st, m) != npos; });
		}

		// The body, comments blanked, when every statement in it is a stub's: return 0, pass, todo!() and the like
		std::optional<std::string> stub_body(const scanned& s, const function_info& f, const dialect d)
		{
			const std::string_view code = s.code;
			const auto from = s.offset(static_cast<size_t>(f.line));
			const auto to = s.offset(static_cast<size_t>(f.end_line)) + s.lines[static_cast<size_t>(f.end_line)].size();
			auto open = npos;
			auto close = to;
			if (d == dialect::python)
			{
				auto depth = 0;
				for (auto k = from; k < to && open == npos; ++k)
				{
					const auto c = code[k];
					if (c == '(' || c == '[' || c == '{') ++depth;
					else if (c == ')' || c == ']' || c == '}') --depth;
					else if (c == ':' && depth == 0) open = k;
				}
			}
			else
			{
				close = code.substr(0, to).rfind('}');
				if (close == npos || close < from) return std::nullopt;
				open = match_open(code, close, from);
			}
			if (open == npos) return std::nullopt;

			std::string body(s.text.substr(open + 1, close - open - 1));
			const auto first = std::ranges::lower_bound(s.comments, static_cast<uint32_t>(open + 1), {},
			                                            [](const piece& p) { return p.begin + p.length; });
			for (auto it = first; it != s.comments.end() && it->begin < close; ++it)
			{
				const auto b = std::max<size_t>(it->begin, open + 1);
				const auto e = std::min<size_t>(it->begin + it->length, close);
				for (auto k = b; k < e; ++k) body[k - open - 1] = ' ';
			}

			// Statements end at semicolons and line ends outside literals
			const auto shape = code.substr(open + 1, close - open - 1);
			size_t start = 0;
			for (size_t k = 0; k <= shape.size(); ++k)
			{
				if (k < shape.size() && shape[k] != ';' && shape[k] != '\n') continue;
				if (!is_stub_statement(std::string_view(body).substr(start, k - start))) return std::nullopt;
				start = k + 1;
			}
			return body;
		}

		constexpr std::array<std::string_view, 5> rust_asserts = {"assert!", "assert_eq!", "assert_ne!", "debug_assert",
		                                                          "should_panic"};
		constexpr std::array<std::string_view, 4> csharp_asserts = {"Assert.", ".Should(", "CollectionAssert.",
		                                                            "StringAssert."};
		constexpr std::array<std::string_view, 3> js_asserts = {"expect(", "assert.", "assert("};
		constexpr std::array<std::string_view, 5> python_asserts = {"assert ", "assert(", "self.assert",
		                                                            "pytest.raises", ".assert_"};
		constexpr std::array<std::string_view, 11> mock_words = {"jest.mock",      "vi.mock",     "mock.patch",
		                                                         "@patch",         "MagicMock(",  "Mock(",
		                                                         "Mockito.mock",   "EXPECT_CALL", "MOCK_METHOD",
		                                                         "Substitute.For", "new Mock<"};
		constexpr std::array<std::string_view, 1> verify_words = {"EXPECT_CALL"};
		constexpr std::array<std::string_view, 10> strict_matchers = {"toEqual",         "toStrictEqual",
		                                                              "toBe(",           "assertEqual",
		                                                              "assert_eq!",      "EXPECT_EQ",
		                                                              "ASSERT_EQ",       "Assert.Equal",
		                                                              "Assert.AreEqual", "should::is_equal("};
		constexpr std::array<std::string_view, 12> weak_matchers = {"toBeTruthy",       "toBeDefined",
		                                                            "not.toBeNull",     "assertTrue",
		                                                            "assertIsNotNone",  "assert!(",
		                                                            "EXPECT_TRUE",      "ASSERT_TRUE",
		                                                            "Assert.True",      "Assert.NotNull",
		                                                            "Assert.IsNotNull", "should::is_equal_true("};
		constexpr std::array<std::string_view, 19> skip_markers = {"DISABLED_",
		                                                           "GTEST_SKIP",
		                                                           "SKIP(",
		                                                           "#[ignore",
		                                                           "[Ignore",
		                                                           "Skip =",
		                                                           "Skip=",
		                                                           "it.skip",
		                                                           "describe.skip",
		                                                           "test.skip",
		                                                           "xit(",
		                                                           "xdescribe(",
		                                                           "it.todo",
		                                                           "test.todo",
		                                                           "@pytest.mark.skip",
		                                                           "@pytest.mark.xfail",
		                                                           "@unittest.skip",
		                                                           "pytest.skip(",
		                                                           "self.skipTest("};

		std::span<const std::string_view> assertion_words(const dialect d)
		{
			switch (d)
			{
			case dialect::rust: return rust_asserts;
			case dialect::csharp: return csharp_asserts;
			case dialect::js: return js_asserts;
			case dialect::python: return python_asserts;
			default: return {};
			}
		}

		// A C or C++ check: should::, an assert_ or a check, expect or verify call, or a macro with CHECK, ASSERT,
		// EXPECT, REQUIRE or VERIFY among its words (IW_CHECK_EQ, BOOST_REQUIRE), a mock's EXPECT_CALL aside
		bool is_cpp_check(const std::string_view id)
		{
			if (id.starts_with("should::")) return true;
			if (id == "assert" || id.starts_with("assert_") || id == "check" || id.starts_with("check_") ||
			    id == "expect" || id == "verify")
				return true;
			if (std::ranges::any_of(id, [](const char c) { return is_lower(c) || c == ':'; }) || id == "EXPECT_CALL")
				return false;
			for (size_t start = 0; start < id.size();)
			{
				auto end = id.find('_', start);
				if (end == npos) end = id.size();
				const auto word = id.substr(start, end - start);
				if (word == "CHECK" || word == "ASSERT" || word == "EXPECT" || word == "REQUIRE" || word == "VERIFY")
					return true;
				start = end + 1;
			}
			return false;
		}

		int count_cpp_assertions(const std::string_view code)
		{
			auto count = 0;
			for (size_t k = 0; k < code.size();)
			{
				if (!is_ident_char(code[k]) || is_digit(code[k]) || (k > 0 && is_ident_char(code[k - 1])))
				{
					++k;
					continue;
				}
				auto e = k;
				while (e < code.size() &&
				       (is_ident_char(code[e]) ||
				        (code[e] == ':' && e + 2 < code.size() && code[e + 1] == ':' && is_ident_char(code[e + 2]))))
					e += code[e] == ':' ? 2 : 1;
				const auto id = code.substr(k, e - k);
				const auto open = skip_space(code, e);
				const auto member = k > 0 &&
				                    (code[k - 1] == '.' || (k > 1 && code[k - 2] == '-' && code[k - 1] == '>'));
				if (open < code.size() && code[open] == '(' && !member && is_cpp_check(id))
				{
					// A word before the name makes it a declaration, as void check(, unless it returns a check
					auto before = k;
					while (before > 0 && is_space(code[before - 1])) --before;
					auto word_start = before;
					while (word_start > 0 && is_ident_char(code[word_start - 1])) --word_start;
					const auto word = code.substr(word_start, before - word_start);
					if (word.empty() || word == "return" || word == "co_return") ++count;
				}
				k = e;
			}
			return count;
		}

		// Assertions in a line of code; a mock's EXPECT_CALL is a mock, not an assertion
		int count_assertions(const std::string_view code, const dialect d)
		{
			if (d == dialect::cpp) return count_cpp_assertions(code);
			const auto words = assertion_words(d);
			auto count = 0;
			for (size_t k = 0; k < code.size(); ++k)
			{
				for (const auto w : words)
				{
					if (code[k] != w.front() || code.compare(k, w.size(), w) != 0) continue;
					if (is_ident_char(w.front()) && k > 0 && is_ident_char(code[k - 1])) continue;
					if (w == "EXPECT_" && code.substr(k + w.size()).starts_with("CALL")) continue;
					++count;
					k += w.size() - 1;
					break;
				}
			}
			return count;
		}

		struct test_unit
		{
			std::string name;
			int line = 0; // its attributes or decorators included
			int end_line = 0;
			bool skipped = false;
		};

		// A test-defining macro: one of test_macros, or a project's own that ends in _TEST or _TEST_CASE (IW_TEST)
		bool is_test_macro(const std::string_view id)
		{
			if (std::ranges::find(test_macros, id) != test_macros.end()) return true;
			return std::ranges::none_of(id, is_lower) && (id.ends_with("_TEST") || id.ends_with("_TEST_CASE"));
		}

		void find_cpp_tests(const scanned& s, std::vector<test_unit>& out)
		{
			const std::string_view all = s.code;
			for (size_t li = 0; li < s.size(); ++li)
			{
				const auto code = s.code_line(li);
				if (code.find("TEST") == npos && code.find("SCENARIO") == npos) continue;
				for (size_t at = 0; at < code.size();)
				{
					if (!is_ident_char(code[at]) || (at > 0 && is_ident_char(code[at - 1])))
					{
						++at;
						continue;
					}
					auto e = at;
					while (e < code.size() && is_ident_char(code[e])) ++e;
					const auto macro = code.substr(at, e - at);
					at = e;
					if (!is_test_macro(macro)) continue;
					const auto open = skip_space(all, s.offset(li) + e);
					if (open >= all.size() || all[open] != '(') continue;
					const auto close = match_bracket(all, open, open + 2000);
					if (close == npos) continue;
					const auto brace = skip_space(all, close + 1);
					if (brace >= all.size() || all[brace] != '{') continue;
					const auto end = match_bracket(all, brace);
					if (end == npos) continue;
					auto name = test_macro_name(s, open, close);
					const auto skipped = name.find("DISABLED_") != npos;
					out.push_back({std::move(name), static_cast<int>(li), s.line_at(end), skipped});
				}
			}
		}

		void find_rust_tests(const scanned& s, std::vector<test_unit>& out)
		{
			const std::string_view all = s.code;
			for (size_t li = 0; li < s.size(); ++li)
			{
				const auto code = s.code_line(li);
				const auto at = code.find("#[");
				if (at == npos) continue;
				auto k = skip_space(code, at + 2);
				const auto start = k;
				while (k < code.size() && (is_ident_char(code[k]) || code[k] == ':')) ++k;
				const auto path = code.substr(start, k - start);
				if (path != "test" && !path.ends_with("::test")) continue;

				const auto from = s.offset(li) + k;
				auto fn = all.find("fn", from);
				while (fn != npos && fn < from + 2000 &&
				       ((fn > 0 && is_ident_char(all[fn - 1])) || fn + 2 >= all.size() || !is_space(all[fn + 2])))
					fn = all.find("fn", fn + 2);
				if (fn == npos || fn >= from + 2000) continue;
				const auto name_start = skip_space(all, fn + 2);
				auto name_end = name_start;
				while (name_end < all.size() && is_ident_char(all[name_end])) ++name_end;
				const auto paren = all.find('(', name_end);
				const auto close = paren == npos ? npos : match_bracket(all, paren, paren + 4000);
				const auto brace = close == npos ? npos : all.find('{', close);
				const auto end = brace == npos ? npos : match_bracket(all, brace);
				if (end == npos) continue;
				out.push_back({std::string(all.substr(name_start, name_end - name_start)), static_cast<int>(li),
				               s.line_at(end), false});
			}
		}

		bool is_test_attribute(std::string_view name)
		{
			static constexpr std::array<std::string_view, 9> names = {"Fact",          "Theory",
			                                                          "Test",          "TestMethod",
			                                                          "TestCase",      "DataTestMethod",
			                                                          "SkippableFact", "SkippableTheory",
			                                                          "TestCaseSource"};
			name = trim(name);
			if (const auto dot = name.rfind('.'); dot != npos) name = name.substr(dot + 1);
			if (name.ends_with("Attribute")) name.remove_suffix(9);
			return std::ranges::find(names, name) != names.end();
		}

		// [Fact], [Theory, Trait("a", "b")]: whether the attribute list from open to close holds a test's
		bool lists_test_attribute(const std::string_view code, const size_t open, const size_t close)
		{
			auto depth = 0;
			auto item = open + 1;
			auto named = false;
			for (auto k = open + 1; k <= close; ++k)
			{
				const auto c = code[k];
				if (c == '(' && depth++ == 0 && !named)
				{
					if (is_test_attribute(code.substr(item, k - item))) return true;
					named = true;
				}
				else if (c == ')') --depth;
				else if ((c == ',' || k == close) && depth == 0)
				{
					if (!named && is_test_attribute(code.substr(item, k - item))) return true;
					item = k + 1;
					named = false;
				}
			}
			return false;
		}

		void find_csharp_tests(const scanned& s, std::vector<test_unit>& out)
		{
			const std::string_view all = s.code;
			for (size_t li = 0; li < s.size(); ++li)
			{
				const auto code = s.code_line(li);
				const auto t = trim(code);
				if (!t.starts_with('[')) continue;
				const auto open = s.offset(li) + static_cast<size_t>(t.data() - code.data());
				const auto close = match_bracket(all, open, open + 2000);
				if (close == npos || !lists_test_attribute(all, open, close)) continue;

				auto k = skip_space(all, close + 1);
				while (k < all.size() && all[k] == '[')
				{
					const auto e = match_bracket(all, k, k + 2000);
					if (e == npos) break;
					k = skip_space(all, e + 1);
				}
				const auto paren = all.find('(', k);
				if (paren == npos || paren > k + 400) continue;
				auto name_end = paren;
				while (name_end > k && is_space(all[name_end - 1])) --name_end;
				if (name_end > k && all[name_end - 1] == '>')
				{
					// A generic method's type parameters
					const auto lt = all.rfind('<', name_end - 1);
					if (lt != npos && lt > k) name_end = lt;
					while (name_end > k && is_space(all[name_end - 1])) --name_end;
				}
				auto name_start = name_end;
				while (name_start > k && is_ident_char(all[name_start - 1])) --name_start;
				const auto params_end = match_bracket(all, paren, paren + 4000);
				if (params_end == npos) continue;
				const auto body = skip_space(all, params_end + 1);
				auto end = npos;
				if (body < all.size() && all[body] == '{') end = match_bracket(all, body);
				else if (all.substr(body).starts_with("=>")) end = all.find(';', body);
				if (end == npos) continue;
				const auto last = s.line_at(end);
				out.push_back(
					{std::string(all.substr(name_start, name_end - name_start)), static_cast<int>(li), last, false});
				li = static_cast<size_t>(last);
			}
		}

		void find_js_tests(const scanned& s, std::vector<test_unit>& out)
		{
			const std::string_view all = s.code;
			for (size_t li = 0; li < s.size(); ++li)
			{
				const auto code = s.code_line(li);
				for (size_t at = 0; at < code.size(); ++at)
				{
					const auto c = code[at];
					if ((c != 'i' && c != 't') ||
					    (at > 0 && (is_ident_char(code[at - 1]) || code[at - 1] == '.' || code[at - 1] == '$')))
						continue;
					const auto rest = code.substr(at);
					size_t k = rest.starts_with("it") ? 2 : rest.starts_with("test") ? 4 : 0;
					if (k == 0 || (k < rest.size() && (is_ident_char(rest[k]) || rest[k] == '$'))) continue;
					auto skipped = false;
					if (k < rest.size() && rest[k] == '.')
					{
						auto e = k + 1;
						while (e < rest.size() && is_ident_char(rest[e])) ++e;
						const auto how = rest.substr(k + 1, e - k - 1);
						if (how == "skip" || how == "todo") skipped = true;
						else if (how != "only" && how != "concurrent" && how != "failing") continue;
						k = e;
					}
					k = skip_space(rest, k);
					if (k >= rest.size() || rest[k] != '(') continue;
					const auto open = s.offset(li) + at + k;
					const auto close = match_bracket(all, open);
					if (close == npos) continue;
					const auto str = std::ranges::lower_bound(s.strings, static_cast<uint32_t>(open), {},
					                                          &piece::begin);
					auto name = str != s.strings.end() && str->begin < close ? std::string(s.text_of(*str))
					                                                         : std::format("test at line {}", li + 1);
					out.push_back({std::move(name), static_cast<int>(li), s.line_at(close), skipped});
					at += k;
				}
			}
		}

		void find_python_tests(const scanned& s, std::vector<test_unit>& out)
		{
			for (size_t li = 0; li < s.size(); ++li)
			{
				const auto code = s.code_line(li);
				auto rest = trim(code);
				if (rest.starts_with("async ")) rest = trim(rest.substr(6));
				if (!rest.starts_with("def test")) continue;
				rest = rest.substr(4);
				size_t e = 0;
				while (e < rest.size() && is_ident_char(rest[e])) ++e;
				std::string name(rest.substr(0, e));
				const auto indent = indent_of(code);

				// The signature may run over lines; the body follows the colon that ends it
				auto header = li;
				auto depth = 0;
				for (auto found = false; header < s.size() && header < li + 50; ++header)
				{
					for (const auto c : s.code_line(header))
					{
						if (c == '(' || c == '[' || c == '{') ++depth;
						else if (c == ')' || c == ']' || c == '}') --depth;
						else if (c == ':' && depth == 0) found = true;
						if (found) break;
					}
					if (found) break;
				}
				auto last = std::min(header, s.size() - 1);
				for (auto k = last + 1; k < s.size(); ++k)
				{
					if (!s.has(k, line_flag::code)) continue;
					if (indent_of(s.code_line(k)) <= indent) break;
					last = k;
				}
				auto first = li;
				while (first > 0 && trim(s.code_line(first - 1)).starts_with('@')) --first;

				// The class, so a test of one name in two classes stays two tests
				for (auto k = li; indent > 0 && k-- > 0;)
				{
					if (!s.has(k, line_flag::code) || indent_of(s.code_line(k)) >= indent) continue;
					if (const auto t = trim(s.code_line(k)); t.starts_with("class "))
					{
						const auto cls = trim(t.substr(6));
						size_t ce = 0;
						while (ce < cls.size() && is_ident_char(cls[ce])) ++ce;
						name = std::format("{}.{}", cls.substr(0, ce), name);
					}
					break;
				}
				out.push_back({std::move(name), static_cast<int>(first), static_cast<int>(last), false});
			}
		}

		// The test cases a file defines: TEST macros, #[test] fns, [Fact] methods, it() and test() calls, def test_
		std::vector<test_unit> test_cases(const scanned& s, const dialect d)
		{
			std::vector<test_unit> out;
			switch (d)
			{
			case dialect::cpp: find_cpp_tests(s, out); break;
			case dialect::rust: find_rust_tests(s, out); break;
			case dialect::csharp: find_csharp_tests(s, out); break;
			case dialect::js: find_js_tests(s, out); break;
			case dialect::python: find_python_tests(s, out); break;
			default: break;
			}
			return out;
		}

		// Units pair by name, and a name used twice in order
		std::vector<pairing> pair_units(const std::vector<test_unit>& base, const std::vector<test_unit>& cur)
		{
			std::unordered_map<std::string_view, std::vector<int>> by_name;
			for (size_t b = 0; b < base.size(); ++b) by_name[base[b].name].push_back(static_cast<int>(b));
			std::unordered_map<std::string_view, size_t> taken;
			std::vector<uint8_t> used(base.size(), 0);
			std::vector<pairing> out;
			for (size_t c = 0; c < cur.size(); ++c)
			{
				auto found = -1;
				if (const auto it = by_name.find(cur[c].name); it != by_name.end())
				{
					if (auto& n = taken[cur[c].name]; n < it->second.size()) found = it->second[n++];
				}
				if (found >= 0) used[static_cast<size_t>(found)] = 1;
				out.push_back({found, static_cast<int>(c)});
			}
			for (size_t b = 0; b < base.size(); ++b)
				if (!used[b]) out.push_back({static_cast<int>(b), -1});
			return out;
		}

		// A line with its number and string literals replaced by placeholders, and the literals themselves
		struct literal_shape
		{
			std::string shape;
			std::vector<std::string_view> literals;
		};

		literal_shape shape_of(const std::string_view line)
		{
			literal_shape out;
			auto space = false;
			for (size_t k = 0; k < line.size();)
			{
				const auto c = line[k];
				if (is_space(c))
				{
					space = true;
					++k;
					continue;
				}
				if (space && !out.shape.empty()) out.shape += ' ';
				space = false;
				if (c == '"' || c == '\'' || c == '`')
				{
					auto e = k + 1;
					while (e < line.size() && line[e] != c) e += line[e] == '\\' ? 2 : 1;
					e = std::min(e + 1, line.size());
					out.literals.push_back(line.substr(k, e - k));
					out.shape += "\"$\"";
					k = e;
					continue;
				}
				const auto last = out.shape.empty() ? ' ' : out.shape.back();
				const auto operand = is_ident_char(last) || last == ')' || last == ']' || last == '#' || last == '"';
				const auto sign = c == '-' && !operand && k + 1 < line.size() && is_digit(line[k + 1]);
				if ((is_digit(c) || sign) && (k == 0 || !is_ident_char(line[k - 1])))
				{
					auto e = k + 1;
					while (e < line.size() &&
					       (is_alnum(line[e]) || line[e] == '.' || line[e] == '\'' || line[e] == '_' ||
					        ((line[e] == '+' || line[e] == '-') && (line[e - 1] == 'e' || line[e - 1] == 'E'))))
						++e;
					out.literals.push_back(line.substr(k, e - k));
					out.shape += '#';
					k = e;
					continue;
				}
				out.shape += c;
				++k;
			}
			return out;
		}

		struct file_context
		{
			const file_input& in;
			const limits& lim;
			file_kind kind;
			bool is_test = false;
			scanned base;
			scanned cur;
			line_changes changes;
			file_report& report;

			void add(const signal_kind k, const level severity, const int line, std::string symbol, std::string message,
			         const std::string_view evidence) const
			{
				signal s;
				s.kind = k;
				s.severity = severity;
				s.line = line;
				s.symbol = std::move(symbol);
				s.message = std::move(message);
				s.evidence = clip(evidence);
				report.signals.push_back(std::move(s));
			}
		};

		// Lines with more than braces, so a one-statement body is as short in Allman style as with K&R braces
		int content_lines(const scanned& s, const function_info& f)
		{
			auto count = 0;
			for (auto li = f.line; li <= f.end_line; ++li)
				if (std::ranges::any_of(s.code_line(static_cast<size_t>(li)),
				                        [](const char c) { return !is_space(c) && c != '{' && c != '}' && c != ';'; }))
					++count;
			return count;
		}

		// The length of a constructor's member initializer list, from its colon to its body; 0 for none
		size_t initializer_length(const scanned& s, const function_info& f)
		{
			const std::string_view code = s.code;
			const auto from = s.offset(static_cast<size_t>(f.line));
			const auto to = s.offset(static_cast<size_t>(f.end_line)) + s.lines[static_cast<size_t>(f.end_line)].size();
			const auto close = code.substr(0, to).rfind('}');
			if (close == npos || close < from) return 0;
			const auto open = match_open(code, close, from);
			const auto params = code.find('(', from);
			if (open == npos || params == npos || params >= open) return 0;
			const auto params_end = match_bracket(code, params, open);
			if (params_end == npos) return 0;
			for (auto k = params_end + 1; k < open; ++k)
				if (code[k] == ':' && code[k + 1] != ':' && code[k - 1] != ':') return open - k;
			return 0;
		}

		void function_signals(const file_context& ctx, const function_change& fc, const function_info& f,
		                      const function_info* before)
		{
			const auto& lim = ctx.lim;
			const auto evidence = ctx.cur.lines[static_cast<size_t>(f.line)];
			// Over the limit is a reason to look; past twice it, a function few can follow. A function that grew says
			// so once, as complexity_up; complex_function is for one the change wrote
			const auto severity = fc.new_complexity > 2 * lim.complexity ? level::warning : level::caution;
			if (fc.old_complexity >= 0 && fc.new_complexity - fc.old_complexity >= lim.complexity_rise)
				ctx.add(signal_kind::complexity_up, fc.new_complexity > lim.complexity ? severity : level::caution,
				        f.line, f.name,
				        std::format("{} complexity {} → {}", f.name, fc.old_complexity, fc.new_complexity), evidence);
			if (fc.new_complexity > lim.complexity &&
			    (fc.old_complexity < 0 || (fc.new_complexity > fc.old_complexity &&
			                               fc.new_complexity - fc.old_complexity < lim.complexity_rise)))
				ctx.add(signal_kind::complex_function, severity, f.line, f.name,
				        std::format("{} complexity {}, over {}", f.name, fc.new_complexity, lim.complexity), evidence);
			if (fc.new_lines > lim.function_lines && (fc.old_lines < 0 || fc.new_lines - fc.old_lines >= 20))
				ctx.add(signal_kind::long_function, level::caution, f.line, f.name,
				        fc.old_lines < 0 ? std::format("{} is {} lines", f.name, fc.new_lines)
				                         : std::format("{} grew {} → {} lines", f.name, fc.old_lines, fc.new_lines),
				        evidence);
			if (fc.new_nesting >= lim.nesting && fc.new_nesting > fc.old_nesting)
				ctx.add(signal_kind::deep_nesting, level::caution, f.line, f.name,
				        std::format("{} nests {} deep", f.name, fc.new_nesting), evidence);
			// A body that did something and now does nothing; one that was empty before, as a constructor's whose
			// initializer list was laid out anew, was never full, and one whose initializer list grew handed its
			// work to it
			if (before && fc.old_lines >= 6 && content_lines(ctx.cur, f) <= 3 &&
			    !stub_body(ctx.base, *before, ctx.kind.dia) &&
			    initializer_length(ctx.cur, f) <= initializer_length(ctx.base, *before))
			{
				if (const auto body = stub_body(ctx.cur, f, ctx.kind.dia))
					ctx.add(signal_kind::hollowed_body, level::warning, f.line, f.name,
					        std::format("{} cut from {} lines to {}", f.name, fc.old_lines, fc.new_lines),
					        trim(*body).empty() ? evidence : std::string_view(*body));
			}
		}

		void analyse_functions(const file_context& ctx, const std::vector<function_info>& base_all,
		                       const std::vector<function_info>& cur_all)
		{
			const auto definitions = [](const std::vector<function_info>& all)
			{
				std::vector<function_info> out;
				std::ranges::copy_if(all, std::back_inserter(out), &function_info::body);
				return out;
			};
			const auto base = definitions(base_all);
			const auto cur = definitions(cur_all);
			const auto spans = [](const function_info* f)
			{
				return f && f->end_line > f->line;
			};
			auto& report = ctx.report;
			for (const auto& p : pair_functions(base, ctx.base, cur, ctx.cur))
			{
				const auto* b = p.base >= 0 ? &base[static_cast<size_t>(p.base)] : nullptr;
				const auto* c = p.cur >= 0 ? &cur[static_cast<size_t>(p.cur)] : nullptr;
				if (!spans(b) && !spans(c)) continue;
				if (b && c)
				{
					auto touched = false;
					for (auto li = c->line; li <= c->end_line && !touched; ++li)
						touched = ctx.changes.added[static_cast<size_t>(li)] != 0;
					if (!touched && b->complexity == c->complexity && b->nesting == c->nesting &&
					    line_count(*b) == line_count(*c))
						continue;
				}
				const auto& f = c ? *c : *b;
				function_change fc;
				fc.name = f.name;
				fc.scope = f.scope;
				fc.line = f.line;
				fc.end_line = f.end_line;
				if (b)
				{
					fc.old_complexity = b->complexity;
					fc.old_nesting = b->nesting;
					fc.old_lines = line_count(*b);
				}
				if (c)
				{
					fc.new_complexity = c->complexity;
					fc.new_nesting = c->nesting;
					fc.new_lines = line_count(*c);
					function_signals(ctx, fc, *c, b);
				}
				report.complexity_delta += (c ? c->complexity : 0) - (b ? b->complexity : 0);
				report.functions.push_back(std::move(fc));
			}
			// Those in the current text in its order, then those removed in the baseline's
			std::ranges::stable_sort(report.functions, [](const function_change& x, const function_change& y)
			{
				const auto x_gone = x.new_complexity < 0;
				const auto y_gone = y.new_complexity < 0;
				return x_gone != y_gone ? y_gone : x.line < y.line;
			});
		}

		struct unit_counts
		{
			int asserts = 0;
			int verifies = 0;
			int mocks = 0;
			int changed_asserts = 0; // on the lines the change removed (baseline) or added (current)
			int strict = 0;          // on those lines
			int weak = 0;
			int first_assert = -1; // the first of those lines with an assertion
			int first_weak = -1;
			bool touched = false;
		};

		// The assertions each of a file's helpers makes, by name: a function, not itself a test, that asserts. A test
		// that calls one checks what it checks, as a test refactored to call CheckRoute(...) does
		using helper_asserts = std::unordered_map<std::string_view, int>;

		helper_asserts assertion_helpers(const scanned& s, const std::vector<function_info>& fns,
		                                 const std::vector<test_unit>& units, const dialect d)
		{
			std::unordered_set<std::string_view> tests;
			for (const auto& u : units)
			{
				const auto dot = u.name.find_last_of(".:");
				tests.insert(dot == npos ? std::string_view(u.name) : std::string_view(u.name).substr(dot + 1));
			}
			helper_asserts out;
			for (const auto& f : fns)
			{
				if (!f.body || f.end_line <= f.line || tests.contains(f.name)) continue;
				auto n = 0;
				for (auto li = f.line; li <= f.end_line && static_cast<size_t>(li) < s.size(); ++li)
					n += count_assertions(s.code_line(static_cast<size_t>(li)), d);
				if (n > 0) out[f.name] = n;
			}
			return out;
		}

		int helper_assertions(const std::string_view code, const helper_asserts& helpers)
		{
			if (helpers.empty()) return 0;
			auto n = 0;
			for (size_t k = 0; k < code.size();)
			{
				if (!is_ident_char(code[k]) || is_digit(code[k]) || (k > 0 && is_ident_char(code[k - 1])))
				{
					++k;
					continue;
				}
				auto e = k;
				while (e < code.size() && is_ident_char(code[e])) ++e;
				if (const auto it = helpers.find(code.substr(k, e - k)); it != helpers.end())
					if (const auto open = skip_space(code, e); open < code.size() && code[open] == '(') n += it->second;
				k = e;
			}
			return n;
		}

		unit_counts count_unit(const scanned& s, const test_unit& u, const std::vector<uint8_t>& changed,
		                       const dialect d, const helper_asserts& helpers)
		{
			unit_counts c;
			const auto last = std::min(u.end_line, static_cast<int>(s.size()) - 1);
			for (auto li = std::max(0, u.line); li <= last; ++li)
			{
				const auto code = s.code_line(static_cast<size_t>(li));
				const auto n = count_assertions(code, d);
				c.asserts += n + helper_assertions(code, helpers);
				c.verifies += count_tokens(code, verify_words, true);
				c.mocks += count_tokens(code, mock_words, true);
				if (!changed[static_cast<size_t>(li)]) continue;
				c.touched = true;
				c.changed_asserts += n;
				c.strict += count_tokens(code, strict_matchers, false);
				const auto weak = count_tokens(code, weak_matchers, false);
				c.weak += weak;
				if (n > 0 && c.first_assert < 0) c.first_assert = li;
				if (weak > 0 && c.first_weak < 0) c.first_weak = li;
			}
			return c;
		}

		bool touches(const test_unit& u, const std::vector<uint8_t>& changed)
		{
			for (auto li = std::max(0, u.line); li <= u.end_line && static_cast<size_t>(li) < changed.size(); ++li)
				if (changed[static_cast<size_t>(li)]) return true;
			return false;
		}

		std::string unit_message(const test_unit& u, const std::string_view what)
		{
			return u.name.empty() ? std::string(what) : std::format("{}: {}", u.name, what);
		}

		void check_case(const file_context& ctx, const test_unit& u, const unit_counts& c)
		{
			if (u.skipped) return;
			const auto evidence = ctx.cur.lines[static_cast<size_t>(u.line)];
			if (c.asserts == 0 && c.verifies == 0)
				ctx.add(signal_kind::assertion_free_test, level::caution, u.line, u.name,
				        std::format("{} asserts nothing", u.name), evidence);
			else if (c.mocks >= 3 && c.asserts <= 1)
				ctx.add(signal_kind::mock_heavy_test, level::caution, u.line, u.name,
				        std::format("{}: {} for {}", u.name, counted(static_cast<size_t>(c.mocks), "mock"),
				                    counted(static_cast<size_t>(c.asserts), "assertion")),
				        evidence);
		}

		// An assertion rewritten with only a literal changed: the expectation moved to meet the code
		void check_edited_expectations(const file_context& ctx, const test_unit& bu, const test_unit& cu)
		{
			const auto d = ctx.kind.dia;
			std::vector<std::pair<int, literal_shape>> removed;
			for (auto li = bu.line; li <= bu.end_line; ++li)
			{
				const auto l = static_cast<size_t>(li);
				if (ctx.changes.removed[l] && count_assertions(ctx.base.code_line(l), d) > 0)
					removed.emplace_back(li, shape_of(ctx.base.lines[l]));
			}
			for (auto li = cu.line; li <= cu.end_line && !removed.empty(); ++li)
			{
				const auto l = static_cast<size_t>(li);
				if (!ctx.changes.added[l] || count_assertions(ctx.cur.code_line(l), d) == 0) continue;
				const auto now = shape_of(ctx.cur.lines[l]);
				const auto it = std::ranges::find_if(removed, [&](const auto& r)
				{ return r.second.shape == now.shape && r.second.literals != now.literals; });
				if (it == removed.end()) continue;
				size_t k = 0;
				while (it->second.literals[k] == now.literals[k]) ++k;
				ctx.add(signal_kind::expectation_edited, level::caution, li, cu.name,
				        unit_message(cu, std::format("expected {} → {}", clip(it->second.literals[k], 40),
				                                     clip(now.literals[k], 40))),
				        ctx.cur.lines[l]);
				removed.erase(it);
			}
		}

		void analyse_tests(const file_context& ctx, const std::vector<function_info>& base_all,
		                   const std::vector<function_info>& cur_all)
		{
			const auto d = ctx.kind.dia;
			auto base_units = test_cases(ctx.base, d);
			auto cur_units = test_cases(ctx.cur, d);
			const auto cases = !base_units.empty() || !cur_units.empty();
			if (!cases)
			{
				// Functions stand in for test cases, and failing those the whole file
				const auto stand_in = [](const std::vector<function_info>& fns, std::vector<test_unit>& units)
				{
					for (const auto& f : fns)
						if (f.body && f.end_line > f.line)
							units.push_back(
								{f.scope.empty() ? f.name : f.scope + "::" + f.name, f.line, f.end_line, false});
				};
				stand_in(base_all, base_units);
				stand_in(cur_all, cur_units);
				if (base_units.empty() && cur_units.empty())
				{
					if (ctx.base.size() > 0)
						base_units.push_back({{}, 0, static_cast<int>(ctx.base.size()) - 1, false});
					if (ctx.cur.size() > 0) cur_units.push_back({{}, 0, static_cast<int>(ctx.cur.size()) - 1, false});
				}
			}

			// Where a framework names the tests, the file's other functions that assert are its helpers
			const auto base_helpers = cases ? assertion_helpers(ctx.base, base_all, base_units, d) : helper_asserts{};
			const auto cur_helpers = cases ? assertion_helpers(ctx.cur, cur_all, cur_units, d) : helper_asserts{};
			auto lost_asserts = 0;
			auto gained_asserts = 0;
			std::vector<const test_unit*> lost;
			for (const auto& p : pair_units(base_units, cur_units))
			{
				if (p.cur < 0)
				{
					const auto& bu = base_units[static_cast<size_t>(p.base)];
					if (const auto before = count_unit(ctx.base, bu, ctx.changes.removed, d, base_helpers);
					    before.asserts > 0)
					{
						lost_asserts += before.asserts;
						lost.push_back(&bu);
					}
					continue;
				}
				const auto& cu = cur_units[static_cast<size_t>(p.cur)];
				if (p.base < 0)
				{
					const auto now = count_unit(ctx.cur, cu, ctx.changes.added, d, cur_helpers);
					gained_asserts += now.asserts;
					if (cases) check_case(ctx, cu, now);
					continue;
				}
				const auto& bu = base_units[static_cast<size_t>(p.base)];
				if (!touches(bu, ctx.changes.removed) && !touches(cu, ctx.changes.added)) continue;
				const auto before = count_unit(ctx.base, bu, ctx.changes.removed, d, base_helpers);
				const auto now = count_unit(ctx.cur, cu, ctx.changes.added, d, cur_helpers);
				if (before.asserts - now.asserts >= 1 && before.changed_asserts > now.changed_asserts)
				{
					const auto at = static_cast<size_t>(before.first_assert);
					ctx.add(signal_kind::assertions_removed, level::warning, ctx.changes.to_current[at], cu.name,
					        unit_message(cu, std::format("assertions {} → {}", before.asserts, now.asserts)),
					        ctx.base.lines[at]);
				}
				if (before.strict > now.strict && now.weak > before.weak)
					ctx.add(signal_kind::matcher_loosened, level::caution, now.first_weak, cu.name,
					        unit_message(cu, "an exact matcher became a weaker one"),
					        ctx.cur.lines[static_cast<size_t>(now.first_weak)]);
				if (before.changed_asserts > 0 && now.changed_asserts > 0) check_edited_expectations(ctx, bu, cu);
				if (cases && now.touched) check_case(ctx, cu, now);
			}
			if (lost_asserts > gained_asserts)
			{
				const auto& first = *lost.front();
				const auto line = ctx.cur.size() == 0 ? -1 : ctx.changes.to_current[static_cast<size_t>(first.line)];
				const auto what = counted(static_cast<size_t>(lost_asserts), "assertion");
				const auto message = lost.size() > 1
				                         ? std::format("{} removed with {}", counted(lost.size(), "test"), what)
				                     : first.name.empty() ? std::format("{} removed", what)
				                                          : std::format("test {} removed with {}", first.name, what);
				ctx.add(signal_kind::assertions_removed, level::warning, line,
				        lost.size() == 1 ? first.name : std::string(), message,
				        ctx.base.lines[static_cast<size_t>(first.line)]);
			}

			for_each_new_marker(ctx.base, ctx.cur, ctx.changes, [](const scanned& s, const size_t li)
			{ return first_token(s.code_line(li), skip_markers); }, [&](const size_t li, const std::string_view marker)
			{
				const auto line = static_cast<int>(li);
				const auto unit = std::ranges::find_if(cur_units, [&](const test_unit& u)
				{ return u.line <= line && line <= u.end_line; });
				// A skip that says why - #[ignore = "needs a live store"], reason= - is a decision to check; one that
				// does not may be a failure hidden
				const auto text = ctx.cur.lines[li];
				const auto reasoned = ifind(text, "reason") != npos ||
				                      (marker.starts_with("#[ignore") && text.find('"') != npos) ||
				                      (marker.starts_with("Skip") && text.find('"') != npos);
				ctx.add(signal_kind::test_skipped, reasoned ? level::caution : level::warning, line,
				        cases && unit != cur_units.end() ? unit->name : std::string(),
				        std::format("test skipped with {}", marker), text);
			});
		}

		// A literal that starts test_, compared against, as in if (name == "test_login")
		std::string_view special_case_in(const scanned& s, const size_t li)
		{
			static constexpr std::array<std::string_view, 5> phrases = {"special case for test",
			                                                            "special-case for test", "make the test pass",
			                                                            "to pass the test", "for the test to pass"};
			static constexpr std::array<std::string_view, 6> comparisons = {"equals(",     "strcmp(",      "compare(",
			                                                                "startswith(", "starts_with(", "contains("};
			const auto line = s.lines[li];
			for (const auto p : phrases)
				if (ifind(line, p) != npos) return p;
			const auto code = s.code_line(li);
			const auto base = s.offset(li);
			for (const auto& p : pieces_on(s.strings, li))
			{
				const auto value = s.text_of(p);
				// A test's own name, not the bare prefix a classifier of test folders and files looks for
				if (!istarts_with(value, "test_") || value.size() == 5 || !is_ident_char(value[5])) continue;
				const auto open = p.begin - base;
				const auto before = trim(code.substr(0, open > 0 ? open - 1 : 0));
				const auto after = trim(code.substr(std::min(code.size(), open + p.length + 1)));
				if (before.ends_with("==") || before.ends_with("!=") || after.starts_with("==") ||
				    after.starts_with("!=") || ends_with_word(before, "case") || ends_with_word(before, "is") ||
				    std::ranges::any_of(comparisons,
				                        [&](const std::string_view c) { return ifind(before, c) != npos; }))
					return value;
			}
			return {};
		}

		// .catch(() => {}), .catch(() => null), .catch(_ => {}), .catch(function () {}), from just after catch
		bool ignores_rejection(const std::string_view code, const size_t after_catch)
		{
			const auto open = skip_space(code, after_catch);
			if (open >= code.size() || code[open] != '(') return false;
			const auto close = match_bracket(code, open, open + 400);
			if (close == npos) return false;
			std::string handler;
			for (const auto c : code.substr(open + 1, close - open - 1))
				if (!is_space(c)) handler += c;
			std::string_view h = handler;
			if (h == "noop" || h.ends_with(".noop")) return true;
			if (h.starts_with("function"))
			{
				const auto params = h.find(')');
				return params != npos && h.substr(params + 1) == "{}";
			}
			auto arrow = h.find("=>");
			if (arrow == npos) return false;
			const auto params = h.substr(0, arrow);
			if (!(params.starts_with('(') && params.ends_with(')')) &&
			    !std::ranges::all_of(params, [](const char c) { return is_ident_char(c) || c == '$'; }))
				return false;
			const auto body = h.substr(arrow + 2);
			return body == "{}" || body == "null" || body == "undefined" || body == "false" || body == "void0" ||
			       body == "{return;}" || body == "{returnnull;}" || body == "{returnundefined;}";
		}

		// Whether the comments starting in [from, to) of the text give a reason: five words or more, where "ignore"
		// or "nothing to do" only says what the code already does
		bool reason_between(const scanned& s, const size_t from, const size_t to)
		{
			auto words = 0;
			for (auto it = std::ranges::lower_bound(s.comments, static_cast<uint32_t>(from), {}, &piece::begin);
			     it != s.comments.end() && it->begin < to; ++it)
			{
				const auto text = s.text_of(*it);
				for (size_t k = 0; k < text.size(); ++k)
					if (is_alpha(text[k]) && (k == 0 || !is_alnum(text[k - 1]))) ++words;
			}
			return words >= 5;
		}

		std::string_view swallowed_error(const scanned& s, const size_t li, const dialect d)
		{
			const auto code = s.code_line(li);
			if (d == dialect::python)
			{
				const auto t = trim(code);
				if (!t.starts_with("except") || (t.size() > 6 && is_ident_char(t[6]))) return {};
				const auto colon = t.find(':');
				if (colon == npos) return {};
				auto caught = trim(t.substr(6, colon - 6));
				if (const auto as = find_word(caught, "as"); as != npos) caught = trim(caught.substr(0, as));
				if (caught.size() >= 2 && caught.front() == '(' && caught.back() == ')')
					caught = trim(caught.substr(1, caught.size() - 2));
				if (!caught.empty() && caught != "Exception" && caught != "BaseException") return {};
				const auto idle = [](const std::string_view x)
				{
					return x == "pass" || x == "...";
				};
				if (const auto rest = trim(t.substr(colon + 1)); !rest.empty())
					return idle(rest) && !reason_between(s, s.offset(li), s.offset(li) + s.lines[li].size())
					           ? "exception silenced with pass"
					           : std::string_view{};
				auto k = li + 1;
				while (k < s.size() && !s.has(k, line_flag::code)) ++k;
				if (k >= s.size() || !idle(trim(s.code_line(k)))) return {};
				if (reason_between(s, s.offset(li), s.offset(k) + s.lines[k].size())) return {};
				auto after = k + 1;
				while (after < s.size() && !s.has(after, line_flag::code)) ++after;
				if (after < s.size() && indent_of(s.code_line(after)) >= indent_of(s.code_line(k))) return {};
				return "exception silenced with pass";
			}
			if (d == dialect::rust)
			{
				const auto t = trim(code);
				if (!t.starts_with("let _") || t.size() < 6 || (t[5] != ' ' && t[5] != '=' && t[5] != ':')) return {};
				const auto eq = t.find('=');
				return eq != npos && t.find('(', eq) != npos ? "result discarded with let _" : std::string_view{};
			}
			if (d != dialect::cpp && d != dialect::csharp && d != dialect::js && d != dialect::c_like) return {};
			const std::string_view all = s.code;
			for (auto at = find_word(code, "catch"); at != npos; at = find_word(code, "catch", at + 1))
			{
				const auto after = s.offset(li) + at + 5;
				if (at > 0 && code[at - 1] == '.')
				{
					if (ignores_rejection(all, after)) return "promise rejection ignored";
					continue;
				}
				auto k = skip_space(all, after);
				if (k < all.size() && all[k] == '(')
				{
					const auto close = match_bracket(all, k, k + 400);
					if (close == npos) continue;
					k = skip_space(all, close + 1);
				}
				if (k >= all.size() || all[k] != '{') continue;
				// A comment in the block that says why the error is ignored makes it a decision, not an oversight
				if (const auto inner = skip_space(all, k + 1);
				    inner < all.size() && all[inner] == '}' && !reason_between(s, k + 1, inner))
					return "empty catch block";
			}
			return {};
		}

		bool unsafe_block(const std::string_view code)
		{
			for (auto at = find_word(code, "unsafe"); at != npos; at = find_word(code, "unsafe", at + 1))
			{
				const auto rest = trim(code.substr(at + 6));
				if (rest.starts_with('{') || rest.starts_with("fn ") || rest.starts_with("impl")) return true;
			}
			return false;
		}

		// An unsafe block or fn with its SAFETY comment, or a # Safety section, on or just above it: Rust's convention
		// for saying why the block is sound
		bool safety_documented(const scanned& s, const size_t li)
		{
			for (auto k = li > 8 ? li - 8 : 0; k <= li; ++k)
				for (const auto& p : pieces_on(s.comments, k))
					if (ifind(s.text_of(p), "safety") != npos) return true;
			return false;
		}

		std::string_view suppression_in(const scanned& s, const size_t li, const dialect d, const bool is_test)
		{
			static constexpr std::array<std::string_view, 13> in_comments =
				{"NOLINT",          "@ts-ignore", "@ts-expect-error", "@ts-nocheck",     "eslint-disable",
			     "type: ignore",    "noqa",       "pylint: disable",  "pyright: ignore", "NOSONAR",
			     "istanbul ignore", "c8 ignore",  "ReSharper disable"};
			for (const auto& p : pieces_on(s.comments, li))
				if (const auto m = first_token(s.text_of(p), in_comments); !m.empty()) return m;

			const auto code = s.code_line(li);
			const auto t = trim(code);
			switch (d)
			{
			case dialect::cpp:
				if (t.starts_with('#') && find_word(t, "pragma") != npos &&
				    ((find_word(t, "warning") != npos && find_word(t, "disable") != npos) ||
				     t.find("diagnostic ignored") != npos))
					return "#pragma warning(disable";
				break;
			case dialect::csharp:
				if (t.starts_with("#pragma") && find_word(t, "warning") != npos && find_word(t, "disable") != npos)
					return "#pragma warning disable";
				if (find_token(code, "SuppressMessage") != npos) return "[SuppressMessage";
				if (unsafe_block(code)) return "unsafe";
				break;
			case dialect::rust:
				if (code.find("#[allow(") != npos || code.find("#![allow(") != npos) return "#[allow(";
				if (unsafe_block(code) && !safety_documented(s, li)) return "unsafe";
				// .expect( says why it cannot fail; .unwrap() does not
				if (!is_test && code.find(".unwrap()") != npos) return ".unwrap()";
				break;
			case dialect::js:
				for (auto at = find_word(code, "as"); at != npos; at = find_word(code, "as", at + 1))
				{
					const auto rest = trim(code.substr(at + 2));
					if (rest.starts_with("any") && (rest.size() == 3 || !is_ident_char(rest[3]))) return "as any";
				}
				break;
			default: break;
			}
			return {};
		}

		// The words of text before at, most recent first, up to count of them
		std::vector<std::string_view> words_before(const std::string_view text, size_t at, const size_t count)
		{
			std::vector<std::string_view> out;
			while (out.size() < count)
			{
				while (at > 0 && !is_alnum(text[at - 1]))
				{
					// A clause ends at a sentence's or a list's punctuation
					if (std::string_view(".;:,!?(").find(text[at - 1]) != npos) return out;
					--at;
				}
				if (at == 0) break;
				auto start = at;
				while (start > 0 && (is_alnum(text[start - 1]) || text[start - 1] == '-' || text[start - 1] == '\''))
					--start;
				out.push_back(text.substr(start, at - start));
				at = start;
			}
			return out;
		}

		std::vector<std::string_view> words_after(const std::string_view text, size_t at, const size_t count)
		{
			std::vector<std::string_view> out;
			while (out.size() < count)
			{
				while (at < text.size() && !is_alnum(text[at]))
				{
					if (std::string_view(".;:!?)").find(text[at]) != npos) return out;
					++at;
				}
				if (at == text.size()) break;
				auto end = at;
				while (end < text.size() && (is_alnum(text[end]) || text[end] == '-' || text[end] == '\'')) ++end;
				out.push_back(text.substr(at, end - at));
				at = end;
			}
			return out;
		}

		bool is_one_of(const std::string_view word, const std::span<const std::string_view> words)
		{
			return std::ranges::any_of(words, [&](const std::string_view w) { return core::icmp(word, w) == 0; });
		}

		// "placeholder" as a stub says it: a placeholder implementation, value or return, or this is, as or just a
		// placeholder - not a placeholder jump, text or file, which are things
		bool stub_placeholder(const std::string_view text, const size_t at, const size_t end)
		{
			static constexpr std::array<std::string_view, 14> stub_nouns = {"implementation", "impl",     "logic",
			                                                                "code",           "value",    "values",
			                                                                "data",           "body",     "return",
			                                                                "result",         "response", "function",
			                                                                "method",         "until"};
			static constexpr std::array<std::string_view, 5> stub_verbs = {"is", "as", "just", "only", "merely"};
			if (at > 0 && (text[at - 1] == '-' || text[at - 1] == '_')) return false;
			const auto after = words_after(text, end, 1);
			if (!after.empty() && is_one_of(after.front(), stub_nouns)) return true;
			const auto before = words_before(text, at, 2);
			if (before.size() == 2 && core::icmp(before[0], "a") == 0 && is_one_of(before[1], stub_verbs))
				return after.empty() || core::icmp(after.front(), "for") == 0 || core::icmp(after.front(), "and") == 0;
			// A comment that says placeholder and nothing more
			return before.empty() && after.empty();
		}

		// "for now" as a stub says it: at the start of what it qualifies (for now, just return), or after the
		// shortcut it excuses (do nothing for now, hardcoded for now) - not the room a buffer has for now
		bool stub_for_now(const std::string_view text, const size_t at, const size_t end)
		{
			static constexpr std::array<std::string_view, 24> shortcuts =
				{"just",       "simply",   "nothing",     "return",     "returns", "returning", "hardcode", "hardcoded",
			     "hard-coded", "stub",     "stubbed",     "skip",       "skipped", "ignore",    "ignored",  "assume",
			     "assumed",    "disabled", "unsupported", "simplified", "fake",    "dummy",     "false",    "null"};
			const auto before = words_before(text, at, 4);
			if (before.empty()) return true;
			if (std::ranges::any_of(before, [](const std::string_view w) { return is_one_of(w, shortcuts); }))
				return true;
			const auto after = words_after(text, end, 2);
			return std::ranges::any_of(after, [](const std::string_view w) { return is_one_of(w, shortcuts); });
		}

		// A phrase a stub leaves in a comment or a string, as a word or words of its own
		std::string_view stub_phrase(const std::string_view text, const bool in_string)
		{
			static constexpr std::array<std::string_view, 10> phrases =
				{"not implemented",     "not yet implemented",      "unimplemented",
			     "stub implementation", "in a real implementation", "implementation goes here",
			     "logic goes here",     "code goes here",           "for now",
			     "placeholder"};
			for (const auto p : phrases)
			{
				for (auto at = ifind(text, p); at != npos; at = ifind(text, p, at + 1))
				{
					const auto end = at + p.size();
					if ((at > 0 && is_alnum(text[at - 1])) || (end < text.size() && is_alpha(text[end]))) continue;
					// A lone "placeholder" string is more often an HTML attribute's name than a stub
					if (in_string && p == "placeholder" && text.find(' ') == npos) continue;
					if (p == "placeholder" && !stub_placeholder(text, at, end)) continue;
					if (p == "for now" && !stub_for_now(text, at, end)) continue;
					return p;
				}
			}
			return {};
		}

		std::string_view stub_in(const scanned& s, const size_t li)
		{
			static constexpr std::array<std::string_view, 4> in_code = {"todo!(", "unimplemented!(",
			                                                            "NotImplementedError",
			                                                            "NotImplementedException"};
			if (const auto m = first_token(s.code_line(li), in_code); !m.empty()) return m;
			// A doc comment says what an API does - an error that means "not implemented" - not what is unfinished
			for (const auto& p : pieces_on(s.comments, li))
			{
				const auto text = s.text_of(p);
				if (text.starts_with("///") || text.starts_with("//!") || text.starts_with("/**")) continue;
				if (const auto m = stub_phrase(text, false); !m.empty()) return m;
			}
			// HTTP's 501 is named Not Implemented
			if (s.lines[li].find("501") != npos) return {};
			for (const auto& p : pieces_on(s.strings, li))
				if (const auto m = stub_phrase(s.text_of(p), true); !m.empty()) return m;
			return {};
		}

		std::string_view todo_in(const scanned& s, const size_t li)
		{
			static constexpr std::array<std::string_view, 4> words = {"TODO", "FIXME", "XXX", "HACK"};
			for (const auto& p : pieces_on(s.comments, li))
				for (const auto w : words)
					if (find_word(s.text_of(p), w) != npos) return w;
			return {};
		}

		// Bytes begin to end of a line, and what they look like
		struct finding
		{
			size_t begin = 0;
			size_t end = 0;
			std::string_view label;
		};

		constexpr bool is_base64url(const char c)
		{
			return is_alnum(c) || c == '-' || c == '_';
		}

		// Tokens whose shape gives them away: cloud keys, chat tokens, private keys and JWTs
		std::optional<finding> token_secret(const std::string_view line)
		{
			const auto run = [&](size_t k, bool (*accept)(char))
			{
				const auto from = k;
				while (k < line.size() && accept(line[k])) ++k;
				return k - from;
			};
			const auto starts_word = [&](const size_t k)
			{
				return k == 0 || !is_alnum(line[k - 1]);
			};
			const auto upper_or_digit = [](const char c)
			{
				return is_upper(c) || is_digit(c);
			};
			const auto alnum = [](const char c)
			{
				return is_alnum(c);
			};
			const auto alnum_or_underscore = [](const char c)
			{
				return is_alnum(c) || c == '_';
			};
			const auto alnum_or_dash = [](const char c)
			{
				return is_alnum(c) || c == '-';
			};

			for (auto at = line.find("AKIA"); at != npos; at = line.find("AKIA", at + 1))
				if (starts_word(at) && run(at + 4, upper_or_digit) == 16 &&
				    (at + 20 >= line.size() || !is_alnum(line[at + 20])))
					return finding{at, at + 20, "AWS access key"};
			for (auto at = line.find("gh"); at != npos; at = line.find("gh", at + 1))
			{
				if (!starts_word(at) || at + 4 > line.size() || line[at + 3] != '_' ||
				    std::string_view("pousr").find(line[at + 2]) == npos)
					continue;
				if (const auto n = run(at + 4, alnum); n >= 36) return finding{at, at + 4 + n, "GitHub token"};
			}
			if (const auto at = line.find("github_pat_"); at != npos && starts_word(at))
				if (const auto n = run(at + 11, alnum_or_underscore); n >= 20)
					return finding{at, at + 11 + n, "GitHub token"};
			for (auto at = line.find("xox"); at != npos; at = line.find("xox", at + 1))
			{
				if (!starts_word(at) || at + 5 > line.size() || line[at + 4] != '-' ||
				    std::string_view("abprs").find(line[at + 3]) == npos)
					continue;
				if (const auto n = run(at + 5, alnum_or_dash); n >= 10) return finding{at, at + 5 + n, "Slack token"};
			}
			for (auto at = line.find("AIza"); at != npos; at = line.find("AIza", at + 1))
				if (const auto n = run(at + 4, is_base64url); starts_word(at) && n >= 35)
					return finding{at, at + 4 + n, "Google API key"};
			if (const auto at = line.find("-----BEGIN "); at != npos)
				if (const auto key = line.find("PRIVATE KEY-----", at); key != npos && key - at <= 40)
					return finding{at, line.size(), "private key"};
			for (auto at = line.find("eyJ"); at != npos; at = line.find("eyJ", at + 1))
			{
				if (at > 0 && is_base64url(line[at - 1])) continue;
				auto k = at;
				auto parts = 0;
				for (; parts < 3; ++parts)
				{
					const auto n = run(k, is_base64url);
					if (n < 20) break;
					k += n;
					if (parts == 2) continue;
					if (k >= line.size() || line[k] != '.') break;
					++k;
				}
				if (parts == 3) return finding{at, k, "JWT"};
			}
			return std::nullopt;
		}

		constexpr std::array<std::string_view, 9> credential_words = {"password", "passwd",     "secret",
		                                                              "api_key",  "apikey",     "api-key",
		                                                              "token",    "access_key", "access-key"};

		bool names_credential(const std::string_view text)
		{
			return std::ranges::any_of(credential_words,
			                           [&](const std::string_view w) { return ifind(text, w) != npos; });
		}

		// One long word, no placeholder, and no credential's name, as "access_token" is when it names a token type
		bool credential_value(const std::string_view v)
		{
			static constexpr std::array<std::string_view, 9> placeholders = {"${",       "{{",        "xxx",
			                                                                 "changeme", "change_me", "example",
			                                                                 "your_",    "your-",     "placeholder"};
			if (v.size() < 8 || (v.front() == '<' && v.back() == '>') || std::ranges::any_of(v, is_space)) return false;
			return std::ranges::none_of(placeholders, [&](const std::string_view p) { return ifind(v, p) != npos; }) &&
			       !names_credential(v);
		}

		// password = "...", "api_key": "...", and in configuration, API_KEY=... unquoted
		std::optional<finding> assigned_secret(const scanned& s, const size_t li, const bool config)
		{
			const auto line = s.lines[li];
			const auto base = s.offset(li);
			for (const auto& p : pieces_on(s.strings, li))
			{
				const auto value = s.text_of(p);
				const auto open = p.begin - base;
				if (!credential_value(value) || open == 0) continue;
				auto k = open - 1;
				while (k > 0 && is_space(line[k - 1])) --k;
				if (k == 0) continue;
				const auto op = line[k - 1];
				const auto prior = k >= 2 ? line[k - 2] : ' ';
				if (op == ':' ? prior == ':' : op != '=' || std::string_view("=!<>").find(prior) != npos) continue;
				// The name the value is given: the word before the operator, as env["API_KEY"] or "api_key", not
				// what comes before it on the line, as an Include= before a Version=
				auto to = k - 1;
				while (to > 0 && is_space(line[to - 1])) --to;
				auto from = to;
				while (from > 0 &&
				       (is_alnum(line[from - 1]) || std::string_view("_-.'\"[]").find(line[from - 1]) != npos))
					--from;
				if (names_credential(line.substr(from, to - from)))
					return finding{open, open + value.size(), "credential"};
			}
			if (!config) return std::nullopt;
			auto t = trim(s.code_line(li));
			if (t.starts_with("export ")) t = trim(t.substr(7));
			const auto op = t.find_first_of("=:");
			if (op == npos || op == 0) return std::nullopt;
			const auto value = trim(t.substr(op + 1));
			if (value.empty() || value.front() == '"' || value.front() == '\'' || !names_credential(t.substr(0, op)) ||
			    !credential_value(value))
				return std::nullopt;
			const auto begin = static_cast<size_t>(value.data() - s.code.data()) - base;
			return finding{begin, begin + value.size(), "credential"};
		}

		// A secret's shape anywhere; a credential assigned by name only outside tests, whose fixtures are fakes
		std::optional<finding> find_secret(const scanned& s, const size_t li, const bool config, const bool is_test)
		{
			if (auto f = token_secret(s.lines[li])) return f;
			if (is_test) return std::nullopt;
			return assigned_secret(s, li, config);
		}

		bool ignored_host(const std::string_view host)
		{
			static constexpr std::array<std::string_view, 6> hosts = {"localhost",   "127.0.0.1",   "0.0.0.0",
			                                                          "example.com", "example.org", "example.net"};
			static constexpr std::array<std::string_view, 9> domains =
				{".localhost",      ".example.com", ".example.org", ".example.net",      "w3.org",
			     "json-schema.org", "purl.org",     "xmlsoap.org",  "openxmlformats.org"};
			if (host.empty() || host.front() == '[' || host.find_first_of("${%<") != npos) return true;
			if (std::ranges::any_of(hosts, [&](const std::string_view h) { return core::icmp(host, h) == 0; }))
				return true;
			if (std::ranges::any_of(domains, [&](const std::string_view d) { return iends_with(host, d); }))
				return true;
			return ifind(host, "schema") != npos || ifind(host, "xmlns") != npos;
		}

		// A URL, an IPv4 address or an absolute path inside a string literal
		std::optional<finding> hardcoded_in(const scanned& s, const size_t li)
		{
			const auto line = s.lines[li];
			const auto base = s.offset(li);
			for (const auto& p : pieces_on(s.strings, li))
			{
				const auto v = s.text_of(p);
				const auto at0 = p.begin - base;
				for (auto at = ifind(v, "http"); at != npos; at = ifind(v, "http", at + 1))
				{
					if (at > 0 && is_alnum(v[at - 1])) continue;
					const auto rest = v.substr(at);
					const size_t scheme = istarts_with(rest, "https://") ? 8 : istarts_with(rest, "http://") ? 7 : 0;
					if (scheme == 0) continue;
					auto host_end = scheme;
					while (host_end < rest.size() && std::string_view("/:?#\"' \t)\\").find(rest[host_end]) == npos)
						++host_end;
					if (ignored_host(rest.substr(scheme, host_end - scheme))) continue;
					auto end = host_end;
					while (end < rest.size() && !is_space(rest[end]) && rest[end] != '"' && rest[end] != '\'') ++end;
					return finding{at0 + at, at0 + at + end, "URL"};
				}
				for (size_t k = 0; k < v.size(); ++k)
				{
					if (!is_digit(v[k]) || (k > 0 && (is_alnum(v[k - 1]) || v[k - 1] == '.'))) continue;
					auto e = k;
					auto parts = 0;
					while (parts < 4)
					{
						auto d = e;
						auto value = 0;
						while (d < v.size() && is_digit(v[d]) && d - e < 3) value = value * 10 + (v[d++] - '0');
						if (d == e || value > 255 || (d < v.size() && is_digit(v[d]))) break;
						e = d;
						if (++parts == 4) break;
						if (e >= v.size() || v[e] != '.') break;
						++e;
					}
					if (parts != 4 ||
					    (e < v.size() && (is_alnum(v[e]) || (v[e] == '.' && e + 1 < v.size() && is_digit(v[e + 1])))))
						continue;
					const auto ip = v.substr(k, e - k);
					// Loopback and any-address are not places, and four numbers after "version" are a version
					if (ip.starts_with("127.") || ip == "0.0.0.0" || ifind(line.substr(0, at0), "version") != npos)
						continue;
					return finding{at0 + k, at0 + e, "IP address"};
				}
				for (size_t k = 0; k + 2 < v.size(); ++k)
				{
					const auto drive = is_alpha(v[k]) && v[k + 1] == ':' && (v[k + 2] == '\\' || v[k + 2] == '/') &&
					                   (k == 0 || !is_alnum(v[k - 1]));
					const auto rest = v.substr(k);
					const auto home = v[k] == '/' &&
					                  (k == 0 || std::string_view(" \t=:'\"(,;").find(v[k - 1]) != npos) &&
					                  (rest.starts_with("/home/") || rest.starts_with("/Users/") ||
					                   rest.starts_with("/tmp/"));
					if (!drive && !home) continue;
					auto e = k;
					while (e < v.size() && !is_space(v[e]) && v[e] != '"' && v[e] != '\'') ++e;
					return finding{at0 + k, at0 + e, "path"};
				}
			}
			return std::nullopt;
		}

		std::string_view text_at(const scanned& s, const size_t li, const std::optional<finding>& f)
		{
			return f ? s.lines[li].substr(f->begin, f->end - f->begin) : std::string_view{};
		}

		// Secrets the change added; token_only keeps to the shapes no fixture fakes by chance - cloud keys, chat
		// and GitHub tokens, private keys, JWTs - where a test's or a vendored file's assigned "password" is a fake
		void check_secrets(const file_context& ctx, const bool token_only)
		{
			const auto& cur = ctx.cur;
			const auto config = !ctx.kind.code;
			const auto secret_in = [config, token_only](const scanned& s, const size_t li)
			{
				return text_at(s, li, find_secret(s, li, config, token_only));
			};
			for_each_new_marker(ctx.base, ctx.cur, ctx.changes, secret_in,
			                    [&](const size_t li, const std::string_view secret)
			{
				// The evidence shows the secret's first four characters and stars for the rest, wherever it is
				std::string masked(cur.lines[li]);
				for (auto at = masked.find(secret); at != npos; at = masked.find(secret, at + secret.size()))
					std::fill_n(masked.begin() + static_cast<std::ptrdiff_t>(at + std::min<size_t>(4, secret.size())),
					            secret.size() - std::min<size_t>(4, secret.size()), '*');
				const auto f = find_secret(cur, li, config, token_only);
				ctx.add(signal_kind::secret_added, level::warning, static_cast<int>(li), {},
				        std::format("possible {}", f ? f->label : "secret"), masked);
			});
		}

		void check_lines(const file_context& ctx)
		{
			const auto d = ctx.kind.dia;
			const auto program = ctx.kind.code;
			const auto is_test = ctx.is_test;
			const auto& cur = ctx.cur;
			const auto each = [&](auto&& marker_of, auto&& report)
			{
				for_each_new_marker(ctx.base, ctx.cur, ctx.changes, marker_of, report);
			};

			if (program && !is_test)
				each(special_case_in, [&](const size_t li, const std::string_view m)
				{
					ctx.add(signal_kind::test_special_case, level::warning, static_cast<int>(li), {},
					        std::format("special case for a test: {}", clip(m, 60)), cur.lines[li]);
				});

			const auto swallowed = [d](const scanned& s, const size_t li)
			{
				return swallowed_error(s, li, d);
			};
			each(swallowed, [&](const size_t li, const std::string_view m)
			{
				// Rust's let _ = discards a Result in so many words, a choice to question rather than one hidden
				ctx.add(signal_kind::error_swallowed, d == dialect::rust ? level::caution : level::warning,
				        static_cast<int>(li), {}, std::string(m), cur.lines[li]);
			});
			if (program)
			{
				const auto suppressed = [d, is_test](const scanned& s, const size_t li)
				{
					return suppression_in(s, li, d, is_test);
				};
				each(suppressed, [&](const size_t li, const std::string_view m)
				{
					ctx.add(signal_kind::suppression_added, level::caution, static_cast<int>(li), {},
					        std::format("suppression added: {}", m), cur.lines[li]);
				});
			}
			// A test's mock may leave what it does not need unimplemented
			if (program && !is_test)
				each(stub_in, [&](const size_t li, const std::string_view m)
				{
					ctx.add(signal_kind::stub_added, level::warning, static_cast<int>(li), {},
					        std::format("stub: {}", m), cur.lines[li]);
				});
			each(todo_in, [&](const size_t li, const std::string_view m)
			{
				const auto comments = pieces_on(cur.comments, li);
				ctx.add(signal_kind::todo_added, level::info, static_cast<int>(li), {}, std::format("{} added", m),
				        comments.empty() ? cur.lines[li] : cur.text_of(comments.front()));
			});

			check_secrets(ctx, is_test);
			if (program && !is_test)
			{
				const auto value_in = [](const scanned& s, const size_t li)
				{
					return text_at(s, li, hardcoded_in(s, li));
				};
				each(value_in, [&](const size_t li, const std::string_view value)
				{
					const auto f = hardcoded_in(cur, li);
					ctx.add(signal_kind::hardcoded_value, level::info, static_cast<int>(li), {},
					        std::format("hard-coded {} {}", f ? f->label : "value", clip(value, 80)), cur.lines[li]);
				});
			}
		}

		std::string_view comment_words(std::string_view c)
		{
			c = trim(c);
			while (!c.empty() && std::string_view("/*#!<").find(c.front()) != npos) c.remove_prefix(1);
			if (c.ends_with("*/")) c.remove_suffix(2);
			return trim(c);
		}

		bool has_emoji(const std::string_view t)
		{
			for (size_t k = 0; k < t.size();)
			{
				const auto lead = static_cast<unsigned char>(t[k]);
				size_t len = lead < 0x80             ? 1
				             : (lead & 0xE0) == 0xC0 ? 2
				             : (lead & 0xF0) == 0xE0 ? 3
				             : (lead & 0xF8) == 0xF0 ? 4
				                                     : 1;
				if (len == 1 || k + len > t.size())
				{
					++k;
					continue;
				}
				uint32_t cp = lead & (0xFFu >> (len + 1));
				for (size_t m = 1; m < len; ++m) cp = (cp << 6) | (static_cast<unsigned char>(t[k + m]) & 0x3Fu);
				if ((cp >= 0x1F000 && cp <= 0x1FAFF) || (cp >= 0x2600 && cp <= 0x27BF) ||
				    (cp >= 0x2B00 && cp <= 0x2BFF) || cp == 0x231A || cp == 0x231B || (cp >= 0x23E9 && cp <= 0x23FA))
					return true;
				k += len;
			}
			return false;
		}

		// A comment that tells the story of the code rather than why it is so
		bool narrates(const std::string_view text)
		{
			static constexpr std::array<std::string_view, 7> openers = {"now ",      "first, ",  "next, ",
			                                                            "finally, ", "here we ", "this function ",
			                                                            "we "};
			if (text.empty()) return false;
			if (text.back() == '!' && (text.size() < 2 || text[text.size() - 2] != '!')) return true;
			if (istarts_with(text, "step ") && text.size() > 5 && is_digit(text[5])) return true;
			return std::ranges::any_of(openers, [&](const std::string_view o) { return istarts_with(text, o); }) ||
			       has_emoji(text);
		}

		void check_narration(const file_context& ctx)
		{
			const auto& s = ctx.cur;
			// A new file's header comes before its first line of code and is not counted
			size_t first_code = 0;
			while (first_code < s.size() && !s.has(first_code, line_flag::code)) ++first_code;
			auto comments = 0;
			auto code = 0;
			auto narrating = 0;
			auto first_comment = -1;
			auto first_story = -1;
			std::string_view example;
			for (auto li = first_code; li < s.size(); ++li)
			{
				if (!ctx.changes.added[li]) continue;
				if (s.has(li, line_flag::code)) ++code;
				if (s.has(li, line_flag::doc)) continue;
				if (s.has(li, line_flag::comment) && !s.has(li, line_flag::code) && ++comments == 1)
					first_comment = static_cast<int>(li);
				for (const auto& p : pieces_on(s.comments, li))
				{
					const auto words = comment_words(s.text_of(p));
					if (!narrates(words)) continue;
					if (narrating++ == 0)
					{
						first_story = static_cast<int>(li);
						example = words;
					}
					break;
				}
			}
			if (narrating >= 3)
				ctx.add(signal_kind::narration_comments, level::info, first_story, {},
				        std::format("{} added comments narrate the code", narrating), example);
			else if (comments >= 6 && comments * 10 >= (comments + code) * 4)
				ctx.add(signal_kind::narration_comments, level::info, first_comment, {},
				        std::format("{} comment lines added for {} lines of code", comments, code),
				        comment_words(s.text_of(pieces_on(s.comments, static_cast<size_t>(first_comment)).front())));
		}

		enum class name_style : uint8_t
		{
			other,
			snake,
			camel,
			pascal,
		};

		// The style of a name of two words or more: build_dsm, buildDsm or BuildDsm
		name_style style_of(std::string_view name)
		{
			while (!name.empty() && name.front() == '_') name.remove_prefix(1);
			while (!name.empty() && name.back() == '_') name.remove_suffix(1);
			if (name.empty()) return name_style::other;
			auto upper = false;
			auto lower = false;
			auto underscore = false;
			auto inner_upper = false;
			for (size_t k = 0; k < name.size(); ++k)
			{
				const auto c = name[k];
				if (c == '_') underscore = true;
				else if (is_upper(c))
				{
					upper = true;
					inner_upper = inner_upper || k > 0;
				}
				else if (is_lower(c)) lower = true;
				else if (!is_digit(c)) return name_style::other;
			}
			if (underscore) return lower && !upper ? name_style::snake : name_style::other;
			if (is_lower(name.front()) && inner_upper) return name_style::camel;
			if (is_upper(name.front()) && inner_upper && lower) return name_style::pascal;
			return name_style::other;
		}

		std::string_view style_name(const name_style s)
		{
			switch (s)
			{
			case name_style::snake: return "snake_case";
			case name_style::camel: return "camelCase";
			case name_style::pascal: return "PascalCase";
			default: return "mixed";
			}
		}

		std::string function_key(const function_info& f)
		{
			return f.scope + '\x1f' + f.name;
		}

		void check_naming(const file_context& ctx, const std::vector<function_info>& base_all,
		                  const std::vector<function_info>& cur_all)
		{
			const auto counted = [](const function_info& f)
			{
				if (f.name.empty() || f.name.starts_with("operator") || f.name.starts_with('~') ||
				    f.name.find('.') != npos)
					return false;
				auto owner = std::string_view(f.scope);
				if (const auto sep = owner.find_last_of(":."); sep != npos) owner = owner.substr(sep + 1);
				return f.name != owner;
			};
			std::array<int, 4> votes{};
			std::unordered_set<std::string_view> seen;
			std::unordered_set<std::string> before;
			for (const auto& f : base_all)
			{
				before.insert(function_key(f));
				if (counted(f) && seen.insert(f.name).second) ++votes[static_cast<size_t>(style_of(f.name))];
			}
			const auto samples = votes[1] + votes[2] + votes[3];
			const auto best = std::max_element(votes.begin() + 1, votes.end());
			if (samples < 5 || *best * 10 < samples * 7) return;
			const auto style = static_cast<name_style>(best - votes.begin());

			std::vector<const function_info*> odd;
			std::unordered_set<std::string_view> named;
			for (const auto& f : cur_all)
			{
				if (!counted(f) || before.contains(function_key(f)) || !named.insert(f.name).second) continue;
				if (const auto st = style_of(f.name); st != name_style::other && st != style) odd.push_back(&f);
			}
			if (odd.empty()) return;
			const auto& first = *odd.front();
			std::string names;
			for (size_t i = 0; i < odd.size() && i < 5; ++i) names += std::format("{}{}", i ? ", " : "", odd[i]->name);
			if (odd.size() > 5) names += ", …";
			ctx.add(signal_kind::naming_drift, level::info, first.line, odd.size() == 1 ? first.name : std::string(),
			        odd.size() == 1 ? std::format("{} breaks this file's {} naming", first.name, style_name(style))
			                        : std::format("{} new functions break this file's {} naming: {}", odd.size(),
			                                      style_name(style), names),
			        ctx.cur.lines[static_cast<size_t>(first.line)]);
		}

		void sort_signals(std::vector<signal>& signals)
		{
			std::ranges::stable_sort(signals, [](const signal& a, const signal& b)
			{ return a.severity != b.severity ? a.severity > b.severity : a.line < b.line; });
		}

		// A signal on an added line names the innermost changed function around it, since every added line in a
		// function makes it one of the report's functions
		void name_enclosing_functions(file_report& r)
		{
			for (auto& s : r.signals)
			{
				if (!s.symbol.empty() || s.line < 0) continue;
				const function_change* inner = nullptr;
				for (const auto& f : r.functions)
					if (f.new_complexity >= 0 && f.line <= s.line && s.line <= f.end_line &&
					    (!inner || f.end_line - f.line < inner->end_line - inner->line))
						inner = &f;
				if (inner) s.symbol = inner->name;
			}
		}

		void analyse_test_file(const file_context& ctx, const std::vector<function_info>& base_fns,
		                       const std::vector<function_info>& cur_fns)
		{
			if (!ctx.in.is_deleted)
			{
				analyse_tests(ctx, base_fns, cur_fns);
				return;
			}
			const auto cases = test_cases(ctx.base, ctx.kind.dia);
			auto asserts = 0;
			for (size_t li = 0; li < ctx.base.size(); ++li)
				asserts += count_assertions(ctx.base.code_line(li), ctx.kind.dia);
			// A file with no test and no assertion in it took no check away with it
			if (cases.empty() && asserts == 0) return;
			ctx.add(signal_kind::test_deleted, level::warning, -1, {},
			        cases.empty()
			            ? std::format("test file deleted with {}", counted(static_cast<size_t>(asserts), "assertion"))
			            : std::format("test file deleted with {}", counted(cases.size(), "test")),
			        cases.empty() ? std::string_view{} : ctx.base.lines[static_cast<size_t>(cases.front().line)]);
		}

		// A line that says enough to recognise again: long, not only punctuation, not a comment or an import
		bool is_significant(const scanned& s, const size_t li)
		{
			static constexpr std::array<std::string_view, 9> imports = {"#include", "#import",  "import ",
			                                                            "using ",   "from ",    "use ",
			                                                            "require(", "package ", "extern crate"};
			if (!s.has(li, line_flag::code)) return false;
			const auto t = trim(s.lines[li]);
			if (t.size() < 12 || std::ranges::none_of(t, is_alnum)) return false;
			return std::ranges::none_of(imports, [&](const std::string_view p) { return t.starts_with(p); }) &&
			       t.find("= require(") == npos;
		}

		uint64_t normal_hash(const std::string_view t)
		{
			uint64_t h = 1469598103934665603ull;
			auto space = false;
			for (const auto c : t)
			{
				if (is_space(c))
				{
					space = true;
					continue;
				}
				if (space) h = (h ^ static_cast<uint8_t>(' ')) * 1099511628211ull;
				space = false;
				h = (h ^ static_cast<uint8_t>(c)) * 1099511628211ull;
			}
			return h;
		}

		// Two trimmed lines are the same with any run of white space as one space
		bool normal_equal(const std::string_view a, const std::string_view b)
		{
			size_t i = 0;
			size_t j = 0;
			while (i < a.size() && j < b.size())
			{
				const auto space = is_space(a[i]);
				if (space != is_space(b[j])) return false;
				if (space)
				{
					while (i < a.size() && is_space(a[i])) ++i;
					while (j < b.size() && is_space(b[j])) ++j;
					continue;
				}
				if (a[i++] != b[j++]) return false;
			}
			return i == a.size() && j == b.size();
		}

		struct sig_line
		{
			int line = 0;
			uint64_t hash = 0;
			std::string_view text; // trimmed
		};

		bool same_line(const sig_line& a, const sig_line& b)
		{
			return a.hash == b.hash && normal_equal(a.text, b.text);
		}

		std::vector<sig_line> significant_lines(const scanned& s)
		{
			std::vector<sig_line> out;
			for (size_t li = 0; li < s.size(); ++li)
			{
				if (!is_significant(s, li)) continue;
				const auto t = trim(s.lines[li]);
				out.push_back({static_cast<int>(li), normal_hash(t), t});
			}
			return out;
		}

		// Unchanged lines before each line: a removed and an added line with the same count share a hunk
		std::vector<int> gaps_of(const std::vector<uint8_t>& changed)
		{
			std::vector<int> gaps(changed.size());
			auto same = 0;
			for (size_t i = 0; i < changed.size(); ++i)
			{
				gaps[i] = same;
				if (!changed[i]) ++same;
			}
			return gaps;
		}

		// An input as analyse_change sees it
		struct change_file
		{
			file_kind kind;
			bool is_test = false;
			bool vendored = false;
			scanned base;
			scanned cur;
			std::vector<uint8_t> added;
			std::vector<uint8_t> removed;
			std::vector<int> base_gaps;
			std::vector<int> cur_gaps;
			std::vector<sig_line> removed_sig; // the significant baseline lines the change removed
			std::vector<int> removed_rank;     // each one's place among all the baseline's significant lines
		};

		signal change_signal(const signal_kind k, const level severity, const int line, std::string message,
		                     const std::string_view evidence)
		{
			signal s;
			s.kind = k;
			s.severity = severity;
			s.line = line;
			s.message = std::move(message);
			s.evidence = clip(evidence);
			return s;
		}

		// Added blocks the change removed elsewhere (moved) or the workspace already has (copied)
		class clone_finder
		{
		public:
			clone_finder(const std::span<const file_input> inputs, const std::span<file_report> reports,
			             std::vector<change_file>& files, const change_context& ctx) :
				_inputs(inputs), _reports(reports), _files(files), _ctx(ctx),
				_min_lines(static_cast<size_t>(std::max(2, ctx.min_clone_lines)))
			{
				for (size_t i = 0; i < _files.size(); ++i)
				{
					_input_of.emplace(_inputs[i].path, i);
					auto& f = _files[i];
					const auto all = significant_lines(f.base);
					for (size_t k = 0; k < all.size(); ++k)
					{
						if (!f.removed[static_cast<size_t>(all[k].line)]) continue;
						_removed.push_back(
							{all[k].hash, static_cast<uint32_t>(i), static_cast<uint32_t>(f.removed_sig.size())});
						f.removed_sig.push_back(all[k]);
						f.removed_rank.push_back(static_cast<int>(k));
					}
					_consumed.emplace_back(f.removed_sig.size(), uint8_t{0});
				}
				std::ranges::sort(_removed, {}, &removed_ref::hash);
			}

			void run()
			{
				for (size_t i = 0; i < _files.size(); ++i)
				{
					const auto& f = _files[i];
					if (f.is_test || f.vendored || f.kind.lang == code::source_lang::none || f.cur.size() == 0)
						continue;
					const auto sig = significant_lines(f.cur);
					std::vector<uint8_t> covered(sig.size(), 0);
					for (size_t r0 = 0; r0 < sig.size();)
					{
						auto r1 = r0;
						while (r1 < sig.size() && f.added[static_cast<size_t>(sig[r1].line)]) ++r1;
						if (r1 - r0 >= _min_lines)
						{
							find_moves(i, sig, r0, r1, covered);
							find_copies(i, sig, r0, r1, covered);
						}
						r0 = r1 == r0 ? r0 + 1 : r1;
					}
				}
			}

		private:
			struct removed_ref
			{
				uint64_t hash = 0;
				uint32_t file = 0;
				uint32_t index = 0; // into that file's removed_sig
			};

			// A workspace file a copy may have come from
			struct other_file
			{
				std::string owned;
				scanned text;
				std::vector<sig_line> sig;
				int input = -1;
			};

			void find_moves(const size_t i, const std::vector<sig_line>& sig, const size_t r0, const size_t r1,
			                std::vector<uint8_t>& covered)
			{
				const auto& here = _files[i];
				for (auto a = r0; a < r1;)
				{
					size_t best_len = 0;
					const removed_ref* best = nullptr;
					const auto [lo, hi] = std::ranges::equal_range(_removed, sig[a].hash, {}, &removed_ref::hash);
					for (auto it = lo; it != hi && it - lo < 64; ++it)
					{
						const auto& from = _files[it->file];
						const auto& first = from.removed_sig[it->index];
						// Lines rewritten where they stood have not moved
						if (it->file == i && from.base_gaps[static_cast<size_t>(first.line)] ==
						                         here.cur_gaps[static_cast<size_t>(sig[a].line)])
							continue;
						size_t len = 0;
						while (a + len < r1 && it->index + len < from.removed_sig.size() &&
						       !_consumed[it->file][it->index + len] &&
						       (len == 0 ||
						        from.removed_rank[it->index + len] == from.removed_rank[it->index + len - 1] + 1) &&
						       same_line(sig[a + len], from.removed_sig[it->index + len]))
							++len;
						if (len > best_len)
						{
							best_len = len;
							best = &*it;
						}
					}
					if (best_len < _min_lines)
					{
						++a;
						continue;
					}
					const auto extent = sig[a + best_len - 1].line - sig[a].line + 1;
					const auto lines = static_cast<size_t>(extent);
					const auto& path = _inputs[best->file].path;
					auto s = change_signal(signal_kind::code_moved, level::info, sig[a].line,
					                       best->file == i
					                           ? std::format("{} moved within the file", counted(lines, "line"))
					                           : std::format("{} moved from {}", counted(lines, "line"), path),
					                       sig[a].text);
					s.other_path = path;
					s.other_line = _files[best->file].removed_sig[best->index].line;
					_reports[i].signals.push_back(std::move(s));
					// Removed lines move once; a second paste of them is a copy
					std::fill_n(_consumed[best->file].begin() + best->index, best_len, uint8_t{1});
					std::fill_n(covered.begin() + static_cast<std::ptrdiff_t>(a), best_len, uint8_t{1});
					a += best_len;
				}
			}

			const other_file* open(const std::string& path)
			{
				if (const auto it = _others.find(path); it != _others.end()) return it->second.get();
				auto o = std::make_unique<other_file>();
				std::string_view text;
				if (const auto it = _input_of.find(path); it != _input_of.end())
				{
					// One of the change's own files, as the change left it
					o->input = static_cast<int>(it->second);
					if (!_inputs[it->second].is_deleted) text = _inputs[it->second].current;
				}
				else if (_ctx.read_file)
				{
					if (auto read = _ctx.read_file(path); read && read->size() <= max_file_bytes)
					{
						o->owned = std::move(*read);
						text = o->owned;
					}
				}
				o->text = scan(text, kind_of(path).dia);
				o->sig = significant_lines(o->text);
				return _others.emplace(path, std::move(o)).first->second.get();
			}

			const std::vector<std::string>& containing(const std::string_view needle)
			{
				auto [it, fresh] = _asked.try_emplace(std::string(needle));
				if (fresh)
				{
					++_queries;
					it->second = _ctx.files_containing(needle);
				}
				return it->second;
			}

			void find_copies(const size_t i, const std::vector<sig_line>& sig, const size_t r0, const size_t r1,
			                 std::vector<uint8_t>& covered)
			{
				if (!_ctx.files_containing || !_ctx.read_file) return;
				for (auto s0 = r0; s0 < r1;)
				{
					if (covered[s0])
					{
						++s0;
						continue;
					}
					auto s1 = s0;
					while (s1 < r1 && !covered[s1]) ++s1;
					for (auto pos = s0; s1 - pos >= _min_lines && _queries < _ctx.max_clone_queries;)
					{
						// Each block of a long run asks once, for its most distinctive line
						const auto block_end = std::min(s1, pos + 4 * _min_lines);
						auto d = pos;
						for (auto k = pos; k < block_end; ++k)
							if (sig[k].text.size() > sig[d].text.size()) d = k;
						const auto found = best_copy(i, sig, s0, s1, d, covered);
						if (!found)
						{
							pos = block_end;
							continue;
						}
						_reports[i].signals.push_back(found->first);
						std::fill_n(covered.begin() + static_cast<std::ptrdiff_t>(found->second.first),
						            found->second.second - found->second.first, uint8_t{1});
						pos = std::max(pos + 1, found->second.second);
					}
					s0 = s1;
				}
			}

			// The longest copy around line d of the stretch [s0, s1), as a signal and the stretch lines it covers
			std::optional<std::pair<signal, std::pair<size_t, size_t>>> best_copy(const size_t i,
			                                                                      const std::vector<sig_line>& sig,
			                                                                      const size_t s0, const size_t s1,
			                                                                      const size_t d,
			                                                                      const std::vector<uint8_t>& covered)
			{
				size_t best_len = 0;
				size_t best_start = 0;
				const std::string* best_path = nullptr;
				int best_line = -1;
				size_t candidates = 0;
				for (const auto& path : containing(sig[d].text))
				{
					if (++candidates > 16) break;
					const auto* o = open(path);
					const auto self = o->input == static_cast<int>(i);
					for (size_t q = 0; q < o->sig.size(); ++q)
					{
						if ((self && o->sig[q].line == sig[d].line) || !same_line(o->sig[q], sig[d])) continue;
						size_t back = 0;
						while (d - back > s0 && q > back && !covered[d - back - 1] &&
						       same_line(sig[d - back - 1], o->sig[q - back - 1]))
							++back;
						size_t ahead = 1;
						while (d + ahead < s1 && q + ahead < o->sig.size() && !covered[d + ahead] &&
						       same_line(sig[d + ahead], o->sig[q + ahead]))
							++ahead;
						const auto len = back + ahead;
						if (len < _min_lines || len <= best_len) continue;
						const auto other_first = o->sig[q - back].line;
						const auto other_last = o->sig[q + ahead - 1].line;
						const auto here_first = sig[d - back].line;
						const auto here_last = sig[d + ahead - 1].line;
						if (self && other_first <= here_last && here_first <= other_last) continue;
						if (o->input >= 0)
						{
							// A copy pasted twice in this change is reported where it was pasted second
							const auto& added = _files[static_cast<size_t>(o->input)].added;
							const auto pasted = std::all_of(added.begin() + other_first, added.begin() + other_last + 1,
							                                [](const uint8_t a) { return a != 0; });
							const auto other_first_in_order = o->input < static_cast<int>(i) ||
							                                  (o->input == static_cast<int>(i) &&
							                                   other_last < here_first);
							if (pasted && !other_first_in_order) continue;
						}
						best_len = len;
						best_start = d - back;
						best_path = &path;
						best_line = other_first;
					}
				}
				if (!best_path) return std::nullopt;
				const auto extent = sig[best_start + best_len - 1].line - sig[best_start].line + 1;
				const auto lines = static_cast<size_t>(extent);
				const auto same_file = *best_path == _inputs[i].path;
				auto s = change_signal(signal_kind::code_copied, level::caution, sig[best_start].line,
				                       same_file ? std::format("{} repeat code from line {}", counted(lines, "line"),
				                                               best_line + 1)
				                                 : std::format("{} copied from {}", counted(lines, "line"), *best_path),
				                       sig[d].text);
				s.other_path = *best_path;
				s.other_line = best_line;
				return std::pair{std::move(s), std::pair{best_start, best_start + best_len}};
			}

			static constexpr size_t max_file_bytes = 8u << 20;

			std::span<const file_input> _inputs;
			std::span<file_report> _reports;
			std::vector<change_file>& _files;
			const change_context& _ctx;
			size_t _min_lines = 6;
			size_t _queries = 0;
			std::vector<removed_ref> _removed;
			std::vector<std::vector<uint8_t>> _consumed; // per file, per removed_sig line: already moved
			std::unordered_map<std::string_view, size_t> _input_of;
			std::unordered_map<std::string, std::unique_ptr<other_file>> _others;
			std::unordered_map<std::string, std::vector<std::string>> _asked;
		};

		// folder/rel with . and .. resolved, or nothing where it climbs out of the workspace
		std::optional<std::string> join_path(const std::string_view folder, const std::string_view rel)
		{
			std::vector<std::string_view> parts;
			const auto push = [&](const std::string_view path)
			{
				for (size_t pos = 0; pos <= path.size();)
				{
					auto end = path.find_first_of("/\\", pos);
					if (end == npos) end = path.size();
					const auto part = path.substr(pos, end - pos);
					if (part == "..")
					{
						if (parts.empty()) return false;
						parts.pop_back();
					}
					else if (!part.empty() && part != ".") parts.push_back(part);
					pos = end + 1;
				}
				return true;
			};
			if (!push(folder) || !push(rel)) return std::nullopt;
			std::string out;
			for (const auto p : parts)
			{
				if (!out.empty()) out += '/';
				out += p;
			}
			return out;
		}

		// Whether any candidate exists; an unknown answer, where every candidate climbs out of the workspace, is yes
		bool any_exists(const change_context& ctx,
		                const std::vector<std::pair<std::string_view, std::string>>& candidates)
		{
			auto known = false;
			for (const auto& [folder, rel] : candidates)
			{
				const auto path = join_path(folder, rel);
				if (!path) continue;
				known = true;
				if (ctx.file_exists(*path)) return true;
			}
			return !known;
		}

		// The relative import an added line makes, and whether a file answers it
		std::optional<std::string> unresolved_import(const change_context& ctx, const std::string_view path,
		                                             const scanned& s, const size_t li, const dialect d)
		{
			const auto folder = folder_of(path);
			const auto code = trim(s.code_line(li));
			std::vector<std::pair<std::string_view, std::string>> candidates;
			if (d == dialect::cpp)
			{
				if (!code.starts_with('#') || !trim(code.substr(1)).starts_with("include")) return std::nullopt;
				const auto quoted = pieces_on(s.strings, li);
				if (quoted.empty() || quoted.front().length == 0) return std::nullopt;
				const auto name = s.text_of(quoted.front());
				// The including file's folder, then each folder above it and the include and src folders under those
				candidates.emplace_back(folder, std::string(name));
				for (auto up = folder;; up = folder_of(up))
				{
					candidates.emplace_back(up, std::string(name));
					candidates.emplace_back(up, std::format("include/{}", name));
					candidates.emplace_back(up, std::format("src/{}", name));
					if (up.empty()) break;
				}
				return any_exists(ctx, candidates) ? std::nullopt : std::optional(std::format("include \"{}\"", name));
			}
			if (d == dialect::js)
			{
				const auto base = s.offset(li);
				const auto line_code = s.code_line(li);
				for (const auto& p : pieces_on(s.strings, li))
				{
					const auto spec = s.text_of(p);
					if (!spec.starts_with("./") && !spec.starts_with("../") && spec != "." && spec != "..") continue;
					const auto before = trim(line_code.substr(0, p.begin - base - 1));
					if (!ends_with_word(before, "from") && !ends_with_word(before, "import") &&
					    !before.ends_with("require(") && !before.ends_with("import("))
						continue;
					static constexpr std::array<std::string_view, 6> extensions = {".ts",  ".tsx", ".js",
					                                                               ".jsx", ".mjs", ".cjs"};
					candidates.emplace_back(folder, std::string(spec));
					for (const auto e : extensions)
					{
						candidates.emplace_back(folder, std::format("{}{}", spec, e));
						candidates.emplace_back(folder, std::format("{}/index{}", spec, e));
					}
					// TypeScript imports name the .js its .ts compiles to
					for (const auto& [js, ts] :
					     {std::pair{".js", ".ts"}, std::pair{".js", ".tsx"}, std::pair{".jsx", ".tsx"},
					      std::pair{".mjs", ".mts"}, std::pair{".cjs", ".cts"}})
						if (spec.ends_with(js))
							candidates.emplace_back(folder,
							                        std::format("{}{}", spec.substr(0, spec.size() - std::strlen(js)),
							                                    ts));
					if (!any_exists(ctx, candidates)) return std::format("import '{}'", spec);
					candidates.clear();
				}
				return std::nullopt;
			}
			if (d == dialect::python && code.starts_with("from ."))
			{
				const auto rest = code.substr(5);
				size_t dots = 0;
				while (dots < rest.size() && rest[dots] == '.') ++dots;
				auto end = dots;
				while (end < rest.size() && (is_ident_char(rest[end]) || rest[end] == '.')) ++end;
				std::string module(rest.substr(dots, end - dots));
				std::ranges::replace(module, '.', '/');
				auto package = folder;
				for (size_t k = 1; k < dots; ++k)
				{
					if (package.empty()) return std::nullopt;
					package = folder_of(package);
				}
				if (module.empty())
				{
					// from . import name: a module of that name, or a name the package itself defines
					const auto names = trim(rest.substr(end));
					if (!names.starts_with("import")) return std::nullopt;
					auto first = trim(names.substr(6));
					size_t e = 0;
					while (e < first.size() && is_ident_char(first[e])) ++e;
					candidates.emplace_back(package, std::format("{}.py", first.substr(0, e)));
					candidates.emplace_back(package, std::format("{}/__init__.py", first.substr(0, e)));
					candidates.emplace_back(package, "__init__.py");
				}
				else
				{
					candidates.emplace_back(package, std::format("{}.py", module));
					candidates.emplace_back(package, std::format("{}/__init__.py", module));
				}
				return any_exists(ctx, candidates) ? std::nullopt
				                                   : std::optional(std::format("import {}", trim(rest.substr(0, end))));
			}
			return std::nullopt;
		}

		// Names too general for a test to mention by chance: entry points, framework hooks, constructors, operators
		bool generic_name(const std::string_view name, const std::string_view scope)
		{
			static constexpr std::array<std::string_view, 45> names =
				{"main",  "init",        "run",      "get",     "set",       "draw",   "update",   "render",
			     "paint", "setup",       "teardown", "dispose", "tostring",  "equals", "hashcode", "gethashcode",
			     "clone", "constructor", "default",  "new",     "drop",      "from",   "into",     "begin",
			     "end",   "size",        "clear",    "reset",   "start",     "stop",   "close",    "open",
			     "load",  "save",        "show",     "hide",    "apply",     "handle", "execute",  "invoke",
			     "build", "create",      "make",     "test",    "initialize"};
			if (name.size() < 4 || name.starts_with("operator") || name.starts_with('~') ||
			    (name.starts_with("__") && name.ends_with("__")))
				return true;
			auto owner = scope;
			if (const auto sep = owner.find_last_of(":."); sep != npos) owner = owner.substr(sep + 1);
			if (name == owner) return true;
			return std::ranges::any_of(names, [&](const std::string_view n) { return core::icmp(name, n) == 0; });
		}

		void find_untested(const std::span<const file_input> inputs, const std::span<file_report> reports,
		                   const std::vector<change_file>& files, const change_context& ctx)
		{
			if (!ctx.tests_referencing || !ctx.report_untested) return;
			for (size_t i = 0; i < files.size(); ++i)
			{
				if (files[i].is_test || files[i].vendored || files[i].kind.lang == code::source_lang::none ||
				    inputs[i].is_deleted)
					continue;
				std::vector<const function_change*> candidates;
				std::unordered_set<std::string_view> named;
				for (const auto& f : reports[i].functions)
					if (f.new_complexity >= 0 && !generic_name(f.name, f.scope) && named.insert(f.name).second)
						candidates.push_back(&f);
				// The most complex first, as the riskiest to leave untested
				std::ranges::stable_sort(candidates, std::greater{}, &function_change::new_complexity);
				auto reported = 0;
				auto asked = 0;
				std::vector<signal> found;
				for (const auto* f : candidates)
				{
					if (reported == 5 || asked++ == 20) break;
					if (static_cast<size_t>(f->line) >= files[i].cur.size() || !ctx.tests_referencing(f->name).empty())
						continue;
					auto s = change_signal(signal_kind::untested_change, level::info, f->line,
					                       std::format("no test mentions {}", f->name),
					                       files[i].cur.lines[static_cast<size_t>(f->line)]);
					s.symbol = f->name;
					found.push_back(std::move(s));
					++reported;
				}
				std::ranges::move(found, std::back_inserter(reports[i].signals));
			}
		}

		void find_unresolved_imports(const std::span<const file_input> inputs, const std::span<file_report> reports,
		                             const std::vector<change_file>& files, const change_context& ctx)
		{
			if (!ctx.file_exists) return;
			for (size_t i = 0; i < files.size(); ++i)
			{
				const auto& f = files[i];
				const auto d = f.kind.dia;
				if (f.vendored || (d != dialect::cpp && d != dialect::js && d != dialect::python)) continue;
				for (size_t li = 0; li < f.cur.size(); ++li)
				{
					if (!f.added[li]) continue;
					if (const auto missing = unresolved_import(ctx, inputs[i].path, f.cur, li, d))
						reports[i].signals.push_back(
							change_signal(signal_kind::import_unresolved, level::caution, static_cast<int>(li),
						                  std::format("{} not found", *missing), f.cur.lines[li]));
				}
			}
		}

		// The names of the tests a change took out of a test file, as another file would name them: a TEST macro's
		// own name, or, where the file has no test macros, a removed function's
		std::vector<std::string> lost_test_names(const change_file& f)
		{
			std::vector<std::string> names;
			const auto base = test_cases(f.base, f.kind.dia);
			const auto cur = test_cases(f.cur, f.kind.dia);
			std::unordered_set<std::string> now;
			if (base.empty() && cur.empty())
			{
				for (const auto& c : functions_of(f.cur, f.kind)) now.insert(c.name);
				for (const auto& b : functions_of(f.base, f.kind))
					if (b.body && b.end_line > b.line && b.name.size() >= 6 && !now.contains(b.name))
						names.push_back(b.name);
			}
			else
			{
				for (const auto& c : cur) now.insert(c.name);
				for (const auto& b : base)
				{
					if (now.contains(b.name)) continue;
					const auto dot = b.name.find_last_of(".:");
					names.push_back(dot == npos ? b.name : b.name.substr(dot + 1));
				}
			}
			std::ranges::sort(names);
			names.erase(std::ranges::unique(names).begin(), names.end());
			std::erase_if(names, [](const std::string& n) { return n.empty(); });
			return names;
		}

		struct test_move
		{
			std::string to;
			std::string what;
		};

		// Where most of a test file's removed assertion lines went among the change's other test files
		std::optional<test_move> moved_within_change(const std::span<const file_input> inputs,
		                                             const std::vector<change_file>& files, const size_t i,
		                                             const std::unordered_map<uint64_t, size_t>& added)
		{
			const auto& f = files[i];
			size_t asserts = 0;
			std::unordered_map<size_t, size_t> moved_to; // a file, and how many of the assertions went there
			for (size_t li = 0; li < f.base.size(); ++li)
			{
				if (!f.removed[li] || count_assertions(f.base.code_line(li), f.kind.dia) == 0) continue;
				++asserts;
				if (const auto it = added.find(normal_hash(trim(f.base.lines[li])));
				    it != added.end() && it->second != i)
					++moved_to[it->second];
			}
			size_t moved = 0;
			const std::pair<const size_t, size_t>* most = nullptr;
			for (const auto& entry : moved_to)
			{
				moved += entry.second;
				if (!most || entry.second > most->second) most = &entry;
			}
			if (asserts == 0 || !most || moved * 5 < asserts * 3) return std::nullopt;
			return test_move{inputs[most->first].path, counted(moved, "assertion")};
		}

		// Where most of the tests a file lost are named now: a test file elsewhere in the workspace, as when tests
		// follow their code into a library
		std::optional<test_move> moved_elsewhere(const file_input& in, const change_file& f, const change_context& ctx)
		{
			auto names = lost_test_names(f);
			if (names.empty()) return std::nullopt;
			if (names.size() > 20) names.resize(20);
			const auto own = std::format("/{}", in.path);
			std::unordered_map<std::string, size_t> found_in;
			size_t found = 0;
			for (const auto& name : names)
				for (const auto& path : ctx.tests_referencing(name))
					if (path != in.path && !path.ends_with(own))
					{
						++found_in[path];
						++found;
						break;
					}
			if (found * 5 < names.size() * 3) return std::nullopt;
			const auto most = std::ranges::max_element(found_in, {}, &std::pair<const std::string, size_t>::second);
			return test_move{most->first, counted(found, "test")};
		}

		// Tests the change took out of one file and put in another have moved, not gone: a deleted test file, or
		// tests removed from one, whose assertion lines the change added to another test file or whose names a
		// test file elsewhere in the workspace has
		void find_moved_tests(const std::span<const file_input> inputs, const std::span<file_report> reports,
		                      const std::vector<change_file>& files, const change_context& ctx)
		{
			std::unordered_map<uint64_t, size_t> added; // an added test line, and the file it is in
			for (size_t j = 0; j < files.size(); ++j)
			{
				const auto& f = files[j];
				if (!f.is_test || inputs[j].is_deleted) continue;
				for (size_t li = 0; li < f.cur.size(); ++li)
					if (f.added[li] && is_significant(f.cur, li)) added.emplace(normal_hash(trim(f.cur.lines[li])), j);
			}
			const auto lost = [](const signal& s)
			{
				return s.kind == signal_kind::test_deleted ||
				       (s.kind == signal_kind::assertions_removed && s.message.find(" removed") != npos);
			};
			for (size_t i = 0; i < files.size(); ++i)
			{
				auto& signals = reports[i].signals;
				if (!files[i].is_test || std::ranges::none_of(signals, lost)) continue;
				auto move = moved_within_change(inputs, files, i, added);
				if (!move && ctx.tests_referencing) move = moved_elsewhere(inputs[i], files[i], ctx);
				if (!move) continue;
				std::erase_if(signals, lost);
				auto s = change_signal(signal_kind::code_moved, level::info, -1,
				                       std::format("{} moved to {}", move->what, move->to), {});
				s.other_path = std::move(move->to);
				signals.push_back(std::move(s));
			}
		}
	}

	file_report analyse_file(const file_input& in, const limits& lim)
	{
		file_report report;
		if (!in.is_new && !in.is_deleted && in.baseline == in.current) return report;
		const auto kind = kind_of(in.path);
		auto base = scan(in.is_new ? std::string_view{} : in.baseline, kind.dia);
		auto cur = scan(in.is_deleted ? std::string_view{} : in.current, kind.dia);
		auto changes = compare_lines(base.lines, cur.lines);
		report.added_lines = changes.added_count;
		report.removed_lines = changes.removed_count;
		report.added_ranges = runs_of(changes.added);
		report.removed_ranges = runs_of(changes.removed);
		const file_context ctx{in,
		                       lim,
		                       kind,
		                       in.is_test || looks_like_test(in.path),
		                       std::move(base),
		                       std::move(cur),
		                       std::move(changes),
		                       report};
		// Vendored code is not the project's to review, but a key committed with it is still a key
		if (in.is_vendored)
		{
			if (!in.is_deleted) check_secrets(ctx, true);
			return report;
		}

		const auto base_fns = functions_of(ctx.base, kind);
		const auto cur_fns = functions_of(ctx.cur, kind);
		analyse_functions(ctx, base_fns, cur_fns);
		check_naming(ctx, base_fns, cur_fns);
		if (ctx.is_test && kind.lang != code::source_lang::none) analyse_test_file(ctx, base_fns, cur_fns);
		if (!in.is_deleted)
		{
			check_lines(ctx);
			if (kind.code) check_narration(ctx);
		}
		name_enclosing_functions(report);
		sort_signals(report.signals);
		return report;
	}

	bool looks_generated(const std::string_view text)
	{
		static constexpr std::array<std::string_view, 6> markers = {"@generated",
		                                                            "do not edit",
		                                                            "auto-generated",
		                                                            "autogenerated",
		                                                            "automatically generated",
		                                                            "generated file"};
		size_t end = 0;
		for (auto line = 0; line < 6 && end < text.size(); ++line)
		{
			const auto next = text.find('\n', end);
			end = next == npos ? text.size() : next + 1;
		}
		const auto head = text.substr(0, end);
		return std::ranges::any_of(markers, [&](const std::string_view m) { return ifind(head, m) != npos; });
	}

	void analyse_change(const std::span<const file_input> inputs, const std::span<file_report> reports,
	                    const change_context& ctx, const limits& lim)
	{
		const auto count = std::min(inputs.size(), reports.size());
		std::vector<change_file> files(count);
		for (size_t i = 0; i < count; ++i)
		{
			const auto& in = inputs[i];
			auto& f = files[i];
			f.kind = kind_of(in.path);
			f.is_test = in.is_test || looks_like_test(in.path);
			f.vendored = in.is_vendored;
			if (!in.is_new && !reports[i].removed_ranges.empty()) f.base = scan(in.baseline, f.kind.dia);
			if (!in.is_deleted) f.cur = scan(in.current, f.kind.dia);
			f.added = mask_of(reports[i].added_ranges, f.cur.size());
			f.removed = mask_of(reports[i].removed_ranges, f.base.size());
			f.base_gaps = gaps_of(f.removed);
			f.cur_gaps = gaps_of(f.added);
		}

		clone_finder(inputs.first(count), reports.first(count), files, ctx).run();
		find_moved_tests(inputs.first(count), reports.first(count), files, ctx);
		find_untested(inputs, reports, files, ctx);
		find_unresolved_imports(inputs, reports, files, ctx);
		for (size_t i = 0; i < count; ++i)
		{
			auto& r = reports[i];
			if (!files[i].vendored && r.added_lines + r.removed_lines > lim.large_change_lines)
				r.signals.push_back(
					change_signal(signal_kind::large_change, level::info, -1,
				                  std::format("{} lines added, {} removed", r.added_lines, r.removed_lines), {}));
			name_enclosing_functions(r);
			sort_signals(r.signals);
		}
	}
}
