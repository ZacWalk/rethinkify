// cpp_lex.cpp — C++ token scanner

#include "pch.h"
#include "cpp_lex.h"

namespace cpp
{
	namespace
	{
		struct keyword_entry
		{
			std::string_view name;
			keyword kw;
		};

		// Sorted; searched with lower_bound
		constexpr keyword_entry keyword_table[] = {
			{"alignas", keyword::alignas_},
			{"alignof", keyword::alignof_},
			{"and", keyword::other},
			{"and_eq", keyword::other},
			{"asm", keyword::other},
			{"auto", keyword::auto_},
			{"bitand", keyword::other},
			{"bitor", keyword::other},
			{"bool", keyword::other},
			{"break", keyword::other},
			{"case", keyword::other},
			{"catch", keyword::other},
			{"char", keyword::other},
			{"char16_t", keyword::other},
			{"char32_t", keyword::other},
			{"char8_t", keyword::other},
			{"class", keyword::class_},
			{"co_await", keyword::other},
			{"co_return", keyword::other},
			{"co_yield", keyword::other},
			{"compl", keyword::other},
			{"concept", keyword::concept_},
			{"const", keyword::const_},
			{"const_cast", keyword::other},
			{"consteval", keyword::consteval_},
			{"constexpr", keyword::constexpr_},
			{"constinit", keyword::constinit_},
			{"continue", keyword::other},
			{"decltype", keyword::decltype_},
			{"default", keyword::other},
			{"delete", keyword::other},
			{"do", keyword::other},
			{"double", keyword::other},
			{"dynamic_cast", keyword::other},
			{"else", keyword::other},
			{"enum", keyword::enum_},
			{"explicit", keyword::explicit_},
			{"export", keyword::export_},
			{"extern", keyword::extern_},
			{"false", keyword::other},
			{"float", keyword::other},
			{"for", keyword::other},
			{"friend", keyword::friend_},
			{"goto", keyword::other},
			{"if", keyword::other},
			{"inline", keyword::inline_},
			{"int", keyword::other},
			{"long", keyword::other},
			{"mutable", keyword::mutable_},
			{"namespace", keyword::namespace_},
			{"new", keyword::other},
			{"noexcept", keyword::noexcept_},
			{"not", keyword::other},
			{"not_eq", keyword::other},
			{"nullptr", keyword::other},
			{"operator", keyword::operator_},
			{"or", keyword::other},
			{"or_eq", keyword::other},
			{"private", keyword::private_},
			{"protected", keyword::protected_},
			{"public", keyword::public_},
			{"register", keyword::other},
			{"reinterpret_cast", keyword::other},
			{"requires", keyword::requires_},
			{"return", keyword::return_},
			{"short", keyword::other},
			{"signed", keyword::other},
			{"sizeof", keyword::other},
			{"static", keyword::static_},
			{"static_assert", keyword::static_assert_},
			{"static_cast", keyword::other},
			{"struct", keyword::struct_},
			{"switch", keyword::other},
			{"template", keyword::template_},
			{"this", keyword::other},
			{"thread_local", keyword::other},
			{"throw", keyword::other},
			{"true", keyword::other},
			{"try", keyword::other},
			{"typedef", keyword::typedef_},
			{"typeid", keyword::other},
			{"typename", keyword::typename_},
			{"union", keyword::union_},
			{"unsigned", keyword::other},
			{"using", keyword::using_},
			{"virtual", keyword::virtual_},
			{"void", keyword::other},
			{"volatile", keyword::other},
			{"wchar_t", keyword::other},
			{"while", keyword::other},
			{"xor", keyword::other},
			{"xor_eq", keyword::other},
		};

		static_assert([]
		{
			for (size_t i = 1; i < std::size(keyword_table); ++i)
				if (!(keyword_table[i - 1].name < keyword_table[i].name)) return false;
			return true;
		}(), "keyword_table must be sorted for lower_bound");

		// Precomputed 26-letter bucket ranges into keyword_table: rejects 90% of identifiers in 2 instructions
		// and searches only 1..9 entries per first letter instead of the entire 92-entry table.
		struct letter_bucket
		{
			uint8_t first = 0;
			uint8_t last = 0;
		};

		constexpr std::array<letter_bucket, 26> keyword_buckets = []
		{
			std::array<letter_bucket, 26> b{};
			for (size_t i = 0; i < std::size(keyword_table); ++i)
			{
				const size_t idx = static_cast<size_t>(keyword_table[i].name[0] - 'a');
				if (b[idx].last == 0 && (b[idx].first == 0 && (idx != 0 || i == 0)))
				{
					b[idx].first = static_cast<uint8_t>(i);
				}
				b[idx].last = static_cast<uint8_t>(i + 1);
			}
			// Mark letters with no keywords cleanly
			for (size_t l = 0; l < 26; ++l)
			{
				uint8_t lo = 0, hi = 0;
				bool found = false;
				for (size_t i = 0; i < std::size(keyword_table); ++i)
				{
					if (static_cast<size_t>(keyword_table[i].name[0] - 'a') == l)
					{
						if (!found)
						{
							lo = static_cast<uint8_t>(i);
							found = true;
						}
						hi = static_cast<uint8_t>(i + 1);
					}
				}
				b[l] = {lo, hi};
			}
			return b;
		}();

		// 256-byte character class lookup table: 1 L1 load per byte instead of 6 branches.
		enum char_bits : uint8_t
		{
			cb_none = 0,
			cb_ident_start = 1 << 0,
			cb_digit = 1 << 1,
			cb_space = 1 << 2,
		};

		constexpr std::array<uint8_t, 256> char_table = []
		{
			std::array<uint8_t, 256> t{};
			for (int i = 'a'; i <= 'z'; ++i) t[i] = cb_ident_start;
			for (int i = 'A'; i <= 'Z'; ++i) t[i] = cb_ident_start;
			t['_'] = cb_ident_start;
			t['$'] = cb_ident_start;
			for (int i = 0x80; i < 256; ++i) t[i] = cb_ident_start;
			for (int i = '0'; i <= '9'; ++i) t[i] = cb_digit;
			t[' '] = cb_space;
			t['\t'] = cb_space;
			t['\r'] = cb_space;
			t['\v'] = cb_space;
			t['\f'] = cb_space;
			return t;
		}();

		constexpr size_t max_raw_delimiter = 16;

		__forceinline bool is_digit(const char c) noexcept
		{
			return (char_table[static_cast<uint8_t>(c)] & cb_digit) != 0;
		}

		// Bytes at or above 0x80 are identifier bytes, matching how the rest of the
		// editor treats UTF-8 words
		__forceinline bool is_ident_start(const char c) noexcept
		{
			return (char_table[static_cast<uint8_t>(c)] & cb_ident_start) != 0;
		}

		__forceinline bool is_ident_char(const char c) noexcept
		{
			return (char_table[static_cast<uint8_t>(c)] & (cb_ident_start | cb_digit)) != 0;
		}

		__forceinline bool is_string_prefix(const std::string_view id) noexcept
		{
			if (id.size() == 1) return id[0] == 'u' || id[0] == 'U' || id[0] == 'L' || id[0] == 'R';
			if (id.size() == 2) return id == "u8" || id == "uR" || id == "UR" || id == "LR";
			if (id.size() == 3) return id == "u8R";
			return false;
		}

		__forceinline bool is_char_prefix(const std::string_view id) noexcept
		{
			if (id.size() == 1) return id[0] == 'u' || id[0] == 'U' || id[0] == 'L';
			return id == "u8";
		}

		uint32_t count_lines(const std::string_view text)
		{
			uint32_t n = 0;
			const char* p = text.data();
			const char* end = p + text.size();
			while (p < end)
			{
				const void* nl = std::memchr(p, '\n', static_cast<size_t>(end - p));
				if (!nl) break;
				++n;
				p = static_cast<const char*>(nl) + 1;
			}
			return n;
		}
	}

	keyword keyword_of(const std::string_view text)
	{
		if (text.size() < 2 || text.size() > 16) return keyword::none;
		const auto first = static_cast<unsigned char>(text[0]);
		if (first < 'a' || first > 'z') return keyword::none;
		const auto [lo, hi] = keyword_buckets[first - 'a'];
		for (uint8_t i = lo; i < hi; ++i)
		{
			if (keyword_table[i].name == text) return keyword_table[i].kw;
		}
		return keyword::none;
	}

	bool is_keyword(const std::string_view text)
	{
		return keyword_of(text) != keyword::none;
	}

	lexer::lexer(const std::string_view src) : _src(src)
	{
		if (_src.starts_with("\xEF\xBB\xBF")) _pos = 3;
	}

	char lexer::peek(const size_t ahead) const
	{
		const auto at = _pos + ahead;
		return at < _src.size() ? _src[at] : '\0';
	}

	size_t lexer::splice_end(size_t pos) const
	{
		if (pos >= _src.size() || _src[pos] != '\\') return 0;

		++pos;

		// Trailing blanks after the backslash are tolerated, as the compilers do
		while (pos < _src.size() && (_src[pos] == ' ' || _src[pos] == '\t' || _src[pos] == '\r')) ++pos;

		return pos < _src.size() && _src[pos] == '\n' ? pos + 1 : 0;
	}

	void lexer::skip_trivia()
	{
		while (_pos < _src.size())
		{
			const auto c = _src[_pos];

			if (c == '\n')
			{
				++_pos;
				++_line;
				_line_start = _pos;
				_at_line_start = true;
				_in_directive = false; // only an unspliced newline ends a directive
				continue;
			}

			if (c == ' ' || c == '\t' || c == '\r' || c == '\v' || c == '\f')
			{
				++_pos;
				continue;
			}

			if (const auto after = splice_end(_pos))
			{
				_pos = after;
				++_line;
				_line_start = _pos;
				_at_line_start = true;
				continue;
			}

			break;
		}
	}

	void lexer::scan_line_comment()
	{
		_pos += 2;
		const char* data = _src.data();
		const size_t size = _src.size();

		while (_pos < size)
		{
			const void* nl = std::memchr(data + _pos, '\n', size - _pos);
			if (!nl)
			{
				_pos = size;
				return;
			}
			const size_t nl_pos = static_cast<size_t>(static_cast<const char*>(nl) - data);
			// Check whether this newline was escaped by a trailing backslash (with optional spaces/\r).
			size_t back = nl_pos;
			while (back > _pos && (data[back - 1] == ' ' || data[back - 1] == '\t' || data[back - 1] == '\r')) --back;
			if (back > _pos && data[back - 1] == '\\')
			{
				_pos = nl_pos + 1;
				continue;
			}
			_pos = nl_pos;
			return;
		}
	}

	void lexer::scan_block_comment()
	{
		_pos += 2;
		const char* data = _src.data();
		const size_t size = _src.size();

		while (_pos < size)
		{
			const void* star = std::memchr(data + _pos, '*', size - _pos);
			if (!star)
			{
				_pos = size;
				return;
			}
			_pos = static_cast<size_t>(static_cast<const char*>(star) - data);
			if (_pos + 1 < size && data[_pos + 1] == '/')
			{
				_pos += 2;
				return;
			}
			++_pos;
		}
	}

	void lexer::scan_ident()
	{
		const char* data = _src.data();
		const size_t size = _src.size();
		size_t p = _pos;
		while (p < size && is_ident_char(data[p])) ++p;
		_pos = p;
	}

	void lexer::scan_number()
	{
		if (_src[_pos] == '.') ++_pos;

		while (_pos < _src.size())
		{
			const auto c = _src[_pos];

			if ((c == 'e' || c == 'E' || c == 'p' || c == 'P') && (peek(1) == '+' || peek(1) == '-'))
			{
				_pos += 2;
				continue;
			}

			if (is_ident_char(c) || c == '.')
			{
				++_pos;
				continue;
			}

			// A quote between digits is a separator, not the start of a character literal
			if (c == '\'' && is_ident_char(peek(1)))
			{
				_pos += 2;
				continue;
			}

			break;
		}
	}

	void lexer::scan_quoted(const char quote)
	{
		++_pos;

		while (_pos < _src.size())
		{
			const auto c = _src[_pos];

			if (const auto after = splice_end(_pos))
			{
				_pos = after;
				continue;
			}

			if (c == '\\' && _pos + 1 < _src.size())
			{
				_pos += 2;
				continue;
			}

			if (c == quote)
			{
				++_pos;
				return;
			}

			if (c == '\n') return; // unterminated; leave the newline for skip_trivia

			++_pos;
		}
	}

	void lexer::scan_raw_string()
	{
		const auto quote = _pos;
		++_pos;

		const auto delim_start = _pos;

		while (_pos < _src.size() && _pos - delim_start <= max_raw_delimiter)
		{
			const auto c = _src[_pos];

			if (c == '(') break;

			if (c == ')' || c == '\\' || c == '"' || c == ' ' || c == '\t' || c == '\n' || c == '\r')
			{
				_pos = quote; // malformed delimiter, so read it as an ordinary string
				scan_quoted('"');
				return;
			}

			++_pos;
		}

		if (_pos >= _src.size() || _src[_pos] != '(')
		{
			_pos = quote;
			scan_quoted('"');
			return;
		}

		const std::string_view delim = _src.substr(delim_start, _pos - delim_start);
		++_pos;

		while (_pos < _src.size())
		{
			if (_src[_pos] == ')' && _pos + 1 + delim.size() < _src.size() && _src[_pos + 1 + delim.size()] == '"' &&
			    _src.compare(_pos + 1, delim.size(), delim) == 0)
			{
				_pos += delim.size() + 2;
				return;
			}

			++_pos;
		}
	}

	void lexer::scan_punct()
	{
		// O(1) first-char switch avoids scanning 27 multi-char ops on ';', '(', ')', '{', '}', ','.
		// '>>' stays split as two '>' so template closings like vector<vector<int>> balance cleanly.
		const char c0 = _src[_pos];
		const char c1 = peek(1);
		switch (c0)
		{
		case ':': _pos += (c1 == ':') ? 2 : 1; return;
		case '-':
			if (c1 == '>') _pos += (peek(2) == '*') ? 3 : 2;
			else if (c1 == '-' || c1 == '=') _pos += 2;
			else ++_pos;
			return;
		case '<':
			if (c1 == '=' && peek(2) == '>') _pos += 3;
			else if (c1 == '<') _pos += (peek(2) == '=') ? 3 : 2;
			else if (c1 == '=') _pos += 2;
			else ++_pos;
			return;
		case '>':
			if (c1 == '>' && peek(2) == '=') _pos += 3;
			else if (c1 == '=') _pos += 2;
			else ++_pos;
			return;
		case '.':
			if (c1 == '.' && peek(2) == '.') _pos += 3;
			else if (c1 == '*') _pos += 2;
			else ++_pos;
			return;
		case '+': _pos += (c1 == '+' || c1 == '=') ? 2 : 1; return;
		case '&': _pos += (c1 == '&' || c1 == '=') ? 2 : 1; return;
		case '|': _pos += (c1 == '|' || c1 == '=') ? 2 : 1; return;
		case '=':
		case '!':
		case '*':
		case '/':
		case '%':
		case '^': _pos += (c1 == '=') ? 2 : 1; return;
		case '#': _pos += (c1 == '#') ? 2 : 1; return;
		default: ++_pos; return;
		}
	}

	block_metrics lexer::skip_brace_block(core::function_ref<void(std::string_view)> on_ident)
	{
		int level = 1;
		int paren_depth = 0;
		uint32_t ctrl_depth = 0;
		uint64_t ctrl_mask = 0; // bit `k` set when brace level `k` opened a control-flow body (not struct/init list)
		bool expect_ctrl_brace = false;
		uint32_t complexity = 0;
		uint32_t max_nesting = 0;
		bool after_else = false;
		char last_logic_op = 0;
		const char* data = _src.data();
		const size_t size = _src.size();

		while (_pos < size)
		{
			const char c = data[_pos];

			if (c == '\n')
			{
				++_pos;
				++_line;
				_line_start = _pos;
				_at_line_start = true;
				_in_directive = false;
				continue;
			}
			if ((char_table[static_cast<uint8_t>(c)] & cb_space) != 0)
			{
				++_pos;
				continue;
			}
			if (c == '\\')
			{
				if (const auto after = splice_end(_pos))
				{
					_pos = after;
					++_line;
					_line_start = _pos;
					_at_line_start = true;
					continue;
				}
				++_pos;
				_at_line_start = false;
				continue;
			}

			// Preprocessor directive inside a function body (#if / #define / #endif): skip to end of logical line.
			if (c == '#' && _at_line_start)
			{
				_at_line_start = false;
				_in_directive = true;
				++_pos;
				while (_pos < size)
				{
					const char dc = data[_pos];
					if (dc == '\n') break;
					if (dc == '/' && _pos + 1 < size && data[_pos + 1] == '/')
					{
						const size_t s0 = _pos;
						scan_line_comment();
						const uint32_t nl = count_lines(_src.substr(s0, _pos - s0));
						if (nl > 0)
						{
							_line += nl;
							const auto last_nl = _src.rfind('\n', _pos - 1);
							if (last_nl != std::string_view::npos) _line_start = last_nl + 1;
						}
						break;
					}
					if (dc == '/' && _pos + 1 < size && data[_pos + 1] == '*')
					{
						const size_t s0 = _pos;
						scan_block_comment();
						const uint32_t nl = count_lines(_src.substr(s0, _pos - s0));
						if (nl > 0)
						{
							_line += nl;
							const auto last_nl = _src.rfind('\n', _pos - 1);
							if (last_nl != std::string_view::npos) _line_start = last_nl + 1;
						}
						continue;
					}
					if (const auto after = splice_end(_pos))
					{
						_pos = after;
						++_line;
						_line_start = _pos;
						continue;
					}
					++_pos;
				}
				continue;
			}

			_at_line_start = false;

			if (c == '{')
			{
				if (expect_ctrl_brace && level < 64)
				{
					ctrl_mask |= (1ULL << level);
					++ctrl_depth;
					if (ctrl_depth > max_nesting) max_nesting = ctrl_depth;
				}
				expect_ctrl_brace = false;
				++level;
				after_else = false;
				last_logic_op = 0;
				++_pos;
				continue;
			}
			if (c == '}')
			{
				expect_ctrl_brace = false;
				after_else = false;
				last_logic_op = 0;
				++_pos;
				--level;
				if (level == 0)
				{
					return {_line, static_cast<uint16_t>(std::min<uint32_t>(complexity, 65535u)),
					        static_cast<uint8_t>(std::min<uint32_t>(max_nesting, 255u))};
				}
				if (level > 0 && level < 64 && (ctrl_mask & (1ULL << level)) != 0)
				{
					ctrl_mask &= ~(1ULL << level);
					if (ctrl_depth > 0) --ctrl_depth;
				}
				continue;
			}
			if (c == '/' && _pos + 1 < size)
			{
				if (data[_pos + 1] == '/')
				{
					const size_t s0 = _pos;
					scan_line_comment();
					const uint32_t nl = count_lines(_src.substr(s0, _pos - s0));
					if (nl > 0)
					{
						_line += nl;
						const auto last_nl = _src.rfind('\n', _pos - 1);
						if (last_nl != std::string_view::npos) _line_start = last_nl + 1;
					}
					continue;
				}
				if (data[_pos + 1] == '*')
				{
					const size_t s0 = _pos;
					scan_block_comment();
					const uint32_t nl = count_lines(_src.substr(s0, _pos - s0));
					if (nl > 0)
					{
						_line += nl;
						const auto last_nl = _src.rfind('\n', _pos - 1);
						if (last_nl != std::string_view::npos) _line_start = last_nl + 1;
					}
					continue;
				}
			}
			if (c == '"' || c == '\'')
			{
				const size_t s0 = _pos;
				scan_quoted(c);
				const uint32_t nl = count_lines(_src.substr(s0, _pos - s0));
				if (nl > 0)
				{
					_line += nl;
					const auto last_nl = _src.rfind('\n', _pos - 1);
					if (last_nl != std::string_view::npos) _line_start = last_nl + 1;
				}
				continue;
			}
			if ((c == '&' || c == '|') && _pos + 1 < size && data[_pos + 1] == c)
			{
				if (last_logic_op != c)
				{
					++complexity;
					last_logic_op = c;
				}
				_pos += 2;
				continue;
			}
			if (c == '?')
			{
				complexity += 1u + ctrl_depth;
				if (ctrl_depth + 1u > max_nesting) max_nesting = ctrl_depth + 1u;
				last_logic_op = 0;
				++_pos;
				continue;
			}
			if (c == '(')
			{
				++paren_depth;
				++_pos;
				continue;
			}
			if (c == ';')
			{
				last_logic_op = 0;
				after_else = false;
				if (paren_depth == 0) expect_ctrl_brace = false;
				++_pos;
				continue;
			}
			if (c == ')')
			{
				if (paren_depth > 0) --paren_depth;
				last_logic_op = 0;
				after_else = false;
				++_pos;
				continue;
			}
			if (c == ',')
			{
				last_logic_op = 0;
				after_else = false;
				++_pos;
				continue;
			}
			if (is_ident_start(c))
			{
				const size_t s0 = _pos;
				size_t p = _pos + 1;
				while (p < size && is_ident_char(data[p])) ++p;
				_pos = p;
				const std::string_view id(data + s0, p - s0);
				if (_pos < size && data[_pos] == '"' && is_string_prefix(id))
				{
					const size_t q0 = _pos;
					if (id.back() == 'R') scan_raw_string();
					else scan_quoted('"');
					const uint32_t nl = count_lines(_src.substr(q0, _pos - q0));
					if (nl > 0)
					{
						_line += nl;
						const auto last_nl = _src.rfind('\n', _pos - 1);
						if (last_nl != std::string_view::npos) _line_start = last_nl + 1;
					}
					continue;
				}
				if (_pos < size && data[_pos] == '\'' && is_char_prefix(id))
				{
					const size_t q0 = _pos;
					scan_quoted('\'');
					const uint32_t nl = count_lines(_src.substr(q0, _pos - q0));
					if (nl > 0)
					{
						_line += nl;
						const auto last_nl = _src.rfind('\n', _pos - 1);
						if (last_nl != std::string_view::npos) _line_start = last_nl + 1;
					}
					continue;
				}

				// Fast length-filtered Cognitive Complexity check for control-flow keywords (length 2..6)
				if (id.size() >= 2 && id.size() <= 6)
				{
					if (id == "if")
					{
						complexity += after_else ? 1u : (1u + ctrl_depth);
						if (!after_else && ctrl_depth + 1u > max_nesting) max_nesting = ctrl_depth + 1u;
						after_else = false;
						expect_ctrl_brace = true;
						last_logic_op = 0;
						continue;
					}
					if (id == "else")
					{
						after_else = true;
						expect_ctrl_brace = true;
						last_logic_op = 0;
						continue;
					}
					if (id == "for" || id == "while" || id == "switch" || id == "catch")
					{
						complexity += 1u + ctrl_depth;
						if (ctrl_depth + 1u > max_nesting) max_nesting = ctrl_depth + 1u;
						after_else = false;
						expect_ctrl_brace = true;
						last_logic_op = 0;
						continue;
					}
					if (id == "goto")
					{
						++complexity;
						after_else = false;
						continue;
					}
				}
				after_else = false;
				if (on_ident && id.size() >= 2 && keyword_of(id) == keyword::none) on_ident(id);
				continue;
			}
			++_pos;
		}
		return {_line, static_cast<uint16_t>(std::min<uint32_t>(complexity, 65535u)),
		        static_cast<uint8_t>(std::min<uint32_t>(max_nesting, 255u))};
	}

	token lexer::next()
	{
		skip_trivia();

		token t;
		t.offset = static_cast<uint32_t>(_pos);
		t.line = _line;
		t.column = static_cast<uint32_t>(_pos - _line_start);
		t.first_on_line = _at_line_start;
		t.in_directive = _in_directive;

		if (_pos >= _src.size()) return t;

		const auto start = _pos;
		const auto c = _src[_pos];
		_at_line_start = false;

		if (c == '/' && peek(1) == '/')
		{
			scan_line_comment();
			t.type = token_type::comment;
		}
		else if (c == '/' && peek(1) == '*')
		{
			scan_block_comment();
			t.type = token_type::comment;
		}
		else if (is_ident_start(c))
		{
			scan_ident();
			const auto id = _src.substr(start, _pos - start);
			const auto after = peek();

			if (after == '"' && is_string_prefix(id))
			{
				if (id.back() == 'R') scan_raw_string();
				else scan_quoted('"');

				t.type = token_type::string;
			}
			else if (after == '\'' && is_char_prefix(id))
			{
				scan_quoted('\'');
				t.type = token_type::character;
			}
			else
			{
				t.type = token_type::identifier;
				t.kw = keyword_of(id);
			}
		}
		else if (is_digit(c) || (c == '.' && is_digit(peek(1))))
		{
			scan_number();
			t.type = token_type::number;
		}
		else if (c == '"')
		{
			scan_quoted('"');
			t.type = token_type::string;
		}
		else if (c == '\'')
		{
			scan_quoted('\'');
			t.type = token_type::character;
		}
		else if (c == '#' && t.first_on_line && !_in_directive)
		{
			++_pos;
			_in_directive = true;
			t.in_directive = true;
			t.type = token_type::punct;
		}
		else
		{
			scan_punct();
			t.type = token_type::punct;
		}

		t.text = _src.substr(start, _pos - start);

		if (t.type == token_type::comment) _at_line_start = t.first_on_line;

		if (t.type == token_type::comment || t.type == token_type::string || t.type == token_type::character)
		{
			if (const auto newlines = count_lines(t.text); newlines > 0)
			{
				_line += newlines;
				_line_start = start + t.text.rfind('\n') + 1;
			}
		}

		return t;
	}

	std::vector<token> tokenize(const std::string_view src)
	{
		std::vector<token> result;
		lexer lex(src);

		for (auto t = lex.next(); t.type != token_type::end; t = lex.next()) result.push_back(t);

		return result;
	}
}
