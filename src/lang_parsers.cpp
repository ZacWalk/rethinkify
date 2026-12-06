// lang_parsers.cpp — Disk-speed single-pass declaration, import and identifier scanners for
// Rust (.rs), C# (.cs), TypeScript/JavaScript (.ts/.tsx/.js/.jsx) and Python (.py).
// Every brace-based parser skips function bodies at raw byte speed while feeding non-keyword identifiers
// into idx::file_token_collector in the exact same pass (zero second scan).

#include "pch.h"
#include "lang_parsers.h"

namespace lang
{
	namespace
	{
		constexpr std::array<uint8_t, 256> ident_tbl = []
		{
			std::array<uint8_t, 256> t{};
			for (int i = 'a'; i <= 'z'; ++i) t[i] = 1;
			for (int i = 'A'; i <= 'Z'; ++i) t[i] = 1;
			t['_'] = 1;
			t['$'] = 1;
			for (int i = 0x80; i < 256; ++i) t[i] = 1;
			for (int i = '0'; i <= '9'; ++i) t[i] = 2;
			return t;
		}();

		__forceinline bool is_id_start(const char c) noexcept { return ident_tbl[static_cast<uint8_t>(c)] == 1; }
		__forceinline bool is_id_char(const char c) noexcept { return ident_tbl[static_cast<uint8_t>(c)] != 0; }

		enum class tok_kind : uint8_t
		{
			end,
			ident,
			string,
			punct,
			other,
		};

		struct simple_tok
		{
			std::string_view text;
			uint32_t offset = 0;
			uint32_t line = 0;
			uint32_t col = 0;
			tok_kind kind = tok_kind::end;
		};

		// Fast zero-allocation scanner parameterised for Rust, C# and TypeScript/JS.
		class clike_scanner
		{
		public:
			clike_scanner(const std::string_view src, const code::source_lang lang) : _src(src), _lang(lang)
			{
				if (_src.starts_with("\xEF\xBB\xBF")) _pos = 3;
			}

			[[nodiscard]] uint32_t line() const noexcept { return _line; }

			struct body_metrics
			{
				uint32_t end_line = 0;
				uint16_t complexity = 0;
				uint8_t max_nesting = 0;
			};

			// Skips a balanced `{ ... }` body at raw byte speed, honouring nested comments, raw/verbatim/template
			// strings, measuring Cognitive Complexity & max nesting depth, and emitting identifier tokens directly
			// into `on_ident` for the reverse index.
			body_metrics skip_brace_body(core::function_ref<void(std::string_view)> on_ident)
			{
				int depth = 1;
				int paren_depth = 0;
				uint32_t ctrl_depth = 0;
				uint64_t ctrl_mask = 0;
				bool expect_ctrl_brace = false;
				uint32_t complexity = 0;
				uint32_t max_nesting = 0;
				bool after_else = false;
				char last_logic_op = 0;
				const char* d = _src.data();
				const size_t n = _src.size();

				while (_pos < n)
				{
					const char c = d[_pos];
					if (c == '\n')
					{
						++_pos;
						++_line;
						_line_start = _pos;
						continue;
					}
					if (c == ' ' || c == '\t' || c == '\r')
					{
						++_pos;
						continue;
					}
					if (c == '{')
					{
						if (expect_ctrl_brace && depth < 64)
						{
							ctrl_mask |= (1ULL << depth);
							++ctrl_depth;
							if (ctrl_depth > max_nesting) max_nesting = ctrl_depth;
						}
						expect_ctrl_brace = false;
						++depth;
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
						--depth;
						if (depth == 0)
						{
							return {_line, static_cast<uint16_t>(std::min<uint32_t>(complexity, 65535u)),
							        static_cast<uint8_t>(std::min<uint32_t>(max_nesting, 255u))};
						}
						if (depth > 0 && depth < 64 && (ctrl_mask & (1ULL << depth)) != 0)
						{
							ctrl_mask &= ~(1ULL << depth);
							if (ctrl_depth > 0) --ctrl_depth;
						}
						continue;
					}
					if (c == '/' && _pos + 1 < n)
					{
						if (d[_pos + 1] == '/')
						{
							skip_line_comment();
							continue;
						}
						if (d[_pos + 1] == '*')
						{
							skip_block_comment(_lang == code::source_lang::rust);
							continue;
						}
					}
					if (try_skip_string()) continue;
					if ((c == '&' || c == '|') && _pos + 1 < n && d[_pos + 1] == c)
					{
						if (last_logic_op != c)
						{
							++complexity;
							last_logic_op = c;
						}
						_pos += 2;
						continue;
					}
					if (c == '?' && _lang != code::source_lang::rust &&
					    !(_pos + 1 < n && (d[_pos + 1] == '.' || d[_pos + 1] == '?' || d[_pos + 1] == '[')))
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
					if (is_id_start(c))
					{
						const size_t s0 = _pos++;
						while (_pos < n && is_id_char(d[_pos])) ++_pos;
						const std::string_view id(d + s0, _pos - s0);
						if (id.size() >= 2 && id.size() <= 7)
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
							if (id == "for" || id == "foreach" || id == "while" || id == "loop" || id == "match" ||
							    id == "switch" || id == "catch")
							{
								complexity += 1u + ctrl_depth;
								if (ctrl_depth + 1u > max_nesting) max_nesting = ctrl_depth + 1u;
								after_else = false;
								expect_ctrl_brace = true;
								last_logic_op = 0;
								continue;
							}
						}
						after_else = false;
						if (on_ident && id.size() >= 2) on_ident(id);
						continue;
					}
					++_pos;
				}
				return {_line, static_cast<uint16_t>(std::min<uint32_t>(complexity, 65535u)),
				        static_cast<uint8_t>(std::min<uint32_t>(max_nesting, 255u))};
			}

			simple_tok next()
			{
				const char* d = _src.data();
				const size_t n = _src.size();
				while (_pos < n)
				{
					const char c = d[_pos];
					if (c == '\n')
					{
						++_pos;
						++_line;
						_line_start = _pos;
						continue;
					}
					if (c == ' ' || c == '\t' || c == '\r' || c == '\v' || c == '\f')
					{
						++_pos;
						continue;
					}
					if (c == '/' && _pos + 1 < n)
					{
						if (d[_pos + 1] == '/')
						{
							skip_line_comment();
							continue;
						}
						if (d[_pos + 1] == '*')
						{
							skip_block_comment(_lang == code::source_lang::rust);
							continue;
						}
					}
					// C# preprocessor directive (#if/#region/#nullable/#pragma): skip line
					if (_lang == code::source_lang::csharp && c == '#' && _pos == _line_start)
					{
						skip_line_comment();
						continue;
					}

					const uint32_t off = static_cast<uint32_t>(_pos);
					const uint32_t ln = _line;
					const uint32_t col = static_cast<uint32_t>(_pos - _line_start);

					if (try_skip_string())
						return {_src.substr(off, _pos - off), off, ln, col, tok_kind::string};

					if (is_id_start(c))
					{
						const size_t s0 = _pos++;
						while (_pos < n && is_id_char(d[_pos])) ++_pos;
						return {_src.substr(s0, _pos - s0), off, ln, col, tok_kind::ident};
					}

					if (c >= '0' && c <= '9')
					{
						const size_t s0 = _pos++;
						while (_pos < n && (is_id_char(d[_pos]) || d[_pos] == '.')) ++_pos;
						return {_src.substr(s0, _pos - s0), off, ln, col, tok_kind::other};
					}

					// Multi-char punctuators needed by declarations (::, =>, ->, !=, ==)
					if (c == ':' && _pos + 1 < n && d[_pos + 1] == ':')
					{
						_pos += 2;
						return {"::", off, ln, col, tok_kind::punct};
					}
					if (c == '=' && _pos + 1 < n && d[_pos + 1] == '>')
					{
						_pos += 2;
						return {"=>", off, ln, col, tok_kind::punct};
					}
					if (c == '-' && _pos + 1 < n && d[_pos + 1] == '>')
					{
						_pos += 2;
						return {"->", off, ln, col, tok_kind::punct};
					}
					++_pos;
					return {_src.substr(off, 1), off, ln, col, tok_kind::punct};
				}
				return {{}, static_cast<uint32_t>(_pos), _line, static_cast<uint32_t>(_pos - _line_start), tok_kind::end};
			}

		private:
			void skip_line_comment()
			{
				const void* nl = std::memchr(_src.data() + _pos, '\n', _src.size() - _pos);
				_pos = nl ? static_cast<size_t>(static_cast<const char*>(nl) - _src.data()) : _src.size();
			}

			void skip_block_comment(const bool nested)
			{
				const char* d = _src.data();
				const size_t n = _src.size();
				_pos += 2;
				int depth = 1;
				while (_pos < n && depth > 0)
				{
					if (d[_pos] == '\n')
					{
						++_pos;
						++_line;
						_line_start = _pos;
					}
					else if (nested && d[_pos] == '/' && _pos + 1 < n && d[_pos + 1] == '*')
					{
						++depth;
						_pos += 2;
					}
					else if (d[_pos] == '*' && _pos + 1 < n && d[_pos + 1] == '/')
					{
						--depth;
						_pos += 2;
					}
					else ++_pos;
				}
			}

			bool try_skip_string()
			{
				const char* d = _src.data();
				const size_t n = _src.size();
				const char c = d[_pos];

				// Rust raw strings: r"...", r#"..."#, br#"..."#
				if (_lang == code::source_lang::rust)
				{
					size_t p = _pos;
					if (c == 'b' && p + 1 < n && d[p + 1] == 'r') ++p;
					if (p < n && d[p] == 'r')
					{
						size_t q = p + 1;
						size_t hashes = 0;
						while (q < n && d[q] == '#')
						{
							++hashes;
							++q;
						}
						if (q < n && d[q] == '"')
						{
							_pos = q + 1;
							while (_pos < n)
							{
								if (d[_pos] == '\n')
								{
									++_pos;
									++_line;
									_line_start = _pos;
									continue;
								}
								if (d[_pos] == '"')
								{
									size_t h = 0;
									while (_pos + 1 + h < n && h < hashes && d[_pos + 1 + h] == '#') ++h;
									if (h == hashes)
									{
										_pos += 1 + hashes;
										return true;
									}
								}
								++_pos;
							}
							return true;
						}
					}
					// Rust byte string b"..."
					if (c == 'b' && _pos + 1 < n && d[_pos + 1] == '"')
					{
						++_pos;
						skip_quoted('"', true);
						return true;
					}
					// Rust char literal vs lifetime ('a / 'static): only skip as char literal if closing '\'' within 1..8 bytes
					if (c == '\'')
					{
						if (_pos + 2 < n && d[_pos + 1] == '\\')
						{
							skip_quoted('\'', false);
							return true;
						}
						if (_pos + 2 < n && d[_pos + 2] == '\'')
						{
							_pos += 3;
							return true;
						}
						// Lifetime token — let caller see '\'' as punct followed by ident
						return false;
					}
				}

				// C# verbatim @"...", $@"...", @$"..." and raw triple-quote """..."""
				if (_lang == code::source_lang::csharp)
				{
					if ((c == '@' && _pos + 1 < n && d[_pos + 1] == '"') ||
					    ((c == '$' || c == '@') && _pos + 2 < n && (d[_pos + 1] == '@' || d[_pos + 1] == '$') &&
					     d[_pos + 2] == '"'))
					{
						_pos += (d[_pos + 1] == '"') ? 2 : 3;
						while (_pos < n)
						{
							if (d[_pos] == '\n')
							{
								++_pos;
								++_line;
								_line_start = _pos;
							}
							else if (d[_pos] == '"')
							{
								if (_pos + 1 < n && d[_pos + 1] == '"') _pos += 2; // escaped ""
								else
								{
									++_pos;
									return true;
								}
							}
							else ++_pos;
						}
						return true;
					}
					if (c == '"' && _pos + 2 < n && d[_pos + 1] == '"' && d[_pos + 2] == '"')
					{
						_pos += 3;
						while (_pos < n)
						{
							if (d[_pos] == '\n')
							{
								++_pos;
								++_line;
								_line_start = _pos;
							}
							else if (d[_pos] == '"' && _pos + 2 < n && d[_pos + 1] == '"' && d[_pos + 2] == '"')
							{
								_pos += 3;
								return true;
							}
							else ++_pos;
						}
						return true;
					}
					if (c == '$' && _pos + 1 < n && d[_pos + 1] == '"')
					{
						++_pos;
						skip_quoted('"', false);
						return true;
					}
				}

				// JS/TS template string `...`
				if (_lang == code::source_lang::typescript && c == '`')
				{
					skip_quoted('`', true);
					return true;
				}

				if (c == '"' || c == '\'')
				{
					skip_quoted(c, _lang == code::source_lang::rust);
					return true;
				}
				return false;
			}

			void skip_quoted(const char quote, const bool multiline)
			{
				const char* d = _src.data();
				const size_t n = _src.size();
				++_pos;
				while (_pos < n)
				{
					const char c = d[_pos];
					if (c == '\\' && _pos + 1 < n)
					{
						if (d[_pos + 1] == '\n')
						{
							++_line;
							_line_start = _pos + 2;
						}
						_pos += 2;
						continue;
					}
					if (c == quote)
					{
						++_pos;
						return;
					}
					if (c == '\n')
					{
						if (!multiline) return;
						++_line;
						_line_start = _pos + 1;
					}
					++_pos;
				}
			}

			std::string_view _src;
			code::source_lang _lang;
			size_t _pos = 0;
			size_t _line_start = 0;
			uint32_t _line = 0;
		};

		std::string join_scope(const std::vector<std::pair<std::string, size_t>>& stack, const std::string_view sep)
		{
			std::string out;
			for (const auto& [name, _] : stack)
			{
				if (name.empty()) continue;
				if (!out.empty()) out += sep;
				out += name;
			}
			return out;
		}

		bool is_rust_keyword(const std::string_view w)
		{
			static const std::unordered_set<std::string_view> kw = {
				"as",    "async",  "await", "break", "const", "continue", "crate", "dyn",    "else",  "enum",
				"extern","false",  "fn",    "for",   "if",    "impl",     "in",    "let",    "loop",  "match",
				"mod",   "move",   "mut",   "pub",   "ref",   "return",   "self",  "Self",   "static","struct",
				"super", "trait",  "true",  "type",  "union", "unsafe",   "use",   "where",  "while"};
			return kw.contains(w);
		}

		bool is_csharp_keyword(const std::string_view w)
		{
			static const std::unordered_set<std::string_view> kw = {
				"abstract", "as",       "async",    "await",   "base",      "bool",     "break",    "byte",
				"case",     "catch",    "char",     "checked", "class",     "const",    "continue", "decimal",
				"default",  "delegate", "do",       "double",  "else",      "enum",     "event",    "explicit",
				"extern",   "false",    "file",     "finally", "fixed",     "float",    "for",      "foreach",
				"get",      "global",   "goto",     "if",      "implicit",  "in",       "init",     "int",
				"interface","internal", "is",       "lock",    "long",      "namespace","new",      "null",
				"object",   "operator", "out",      "override","params",    "partial",  "private",  "protected",
				"public",   "readonly", "record",   "ref",     "required",  "return",   "sbyte",    "sealed",
				"set",      "short",    "sizeof",   "static",  "string",    "struct",   "switch",   "this",
				"throw",    "true",     "try",      "typeof",  "uint",      "ulong",    "unchecked","unsafe",
				"ushort",   "using",    "var",      "virtual", "void",      "volatile", "when",     "where",
				"while",    "with",     "yield"};
			return kw.contains(w);
		}

		bool is_ts_keyword(const std::string_view w)
		{
			static const std::unordered_set<std::string_view> kw = {
				"abstract", "any",       "as",        "async",   "await",    "boolean",  "break",    "case",
				"catch",    "class",     "const",     "continue","declare",  "default",  "delete",   "do",
				"else",     "enum",      "export",    "extends", "false",    "finally",  "for",      "from",
				"function", "get",       "if",        "implements","import", "in",       "instanceof","interface",
				"let",      "module",    "namespace", "new",     "null",     "number",   "of",       "override",
				"private",  "protected", "public",    "readonly","return",   "set",      "static",   "string",
				"super",    "switch",    "this",      "throw",   "true",     "try",      "type",     "typeof",
				"undefined","unknown",   "var",       "void",    "while",    "yield"};
			return kw.contains(w);
		}

		bool is_python_keyword(const std::string_view w)
		{
			static const std::unordered_set<std::string_view> kw = {
				"False", "None", "True", "and",  "as",     "assert", "async", "await", "break",  "class", "continue",
				"def",   "del",  "elif", "else", "except", "finally","for",   "from",  "global", "if",    "import",
				"in",    "is",   "lambda","nonlocal","not","or",     "pass",  "raise", "return", "try",   "while",
				"with",  "yield"};
			return kw.contains(w);
		}
		size_t emit_symbol(std::vector<cpp::symbol>& symbols, cpp::name_table& names, const uint32_t file,
		                   const std::string_view scope_str, const std::string_view name, const cpp::symbol_kind kind,
		                   const simple_tok& t, const bool is_def)
		{
			if (name.empty()) return std::numeric_limits<size_t>::max();
			cpp::symbol s;
			s.name = names.id(name);
			s.scope = names.id(scope_str);
			s.file = file;
			s.offset = t.offset;
			s.line = t.line;
			s.end_line = t.line;
			s.column = static_cast<uint16_t>(std::min<uint32_t>(t.col, 65535u));
			s.kind = kind;
			s.flags = is_def ? cpp::symbol_flag::definition : cpp::symbol_flag::none;
			symbols.push_back(s);
			return symbols.size() - 1;
		}
	}

	// =========================================================================
	// Rust (.rs) single-pass declaration & import parser
	// =========================================================================
	std::vector<cpp::symbol> parse_rust(const std::string_view source, const uint32_t file, cpp::name_table& names,
	                                    std::vector<cpp::include_entry>* imports_out,
	                                    idx::file_token_collector* tokens_out)
	{
		std::vector<cpp::symbol> symbols;
		std::vector<std::pair<std::string, size_t>> scopes; // {scope_name, symbol_index or npos}
		clike_scanner sc(source, code::source_lang::rust);

		auto emit = [&](const std::string_view name, const cpp::symbol_kind kind, const simple_tok& t,
		                const bool is_def) -> size_t
		{ return emit_symbol(symbols, names, file, join_scope(scopes, "::"), name, kind, t, is_def); };

		auto feed = [&](const std::string_view id)
		{
			if (tokens_out && id.size() >= 2 && !is_rust_keyword(id)) tokens_out->add_ident(id);
		};

		// Pending declaration state
		cpp::symbol_kind pending_kind = cpp::symbol_kind::unknown;
		bool in_impl = false;
		bool in_use = false;
		bool expect_name = false;
		bool expect_macro_name = false;
		bool saw_for_in_impl = false;
		simple_tok name_tok{};
		std::string impl_target;
		std::string use_path;
		uint32_t use_line = 0;
		int paren = 0;
		int bracket = 0;
		int angle = 0;

		auto reset = [&]
		{
			pending_kind = cpp::symbol_kind::unknown;
			in_impl = false;
			in_use = false;
			expect_name = false;
			expect_macro_name = false;
			saw_for_in_impl = false;
			name_tok = {};
			impl_target.clear();
			use_path.clear();
			angle = 0;
		};

		for (auto t = sc.next(); t.kind != tok_kind::end; t = sc.next())
		{
			if (t.kind == tok_kind::ident) feed(t.text);

			if (t.kind == tok_kind::punct)
			{
				const auto p = t.text;
				if (p == "(") { ++paren; continue; }
				if (p == ")") { if (paren > 0) --paren; continue; }
				if (p == "[") { ++bracket; continue; }
				if (p == "]") { if (bracket > 0) --bracket; continue; }
				if (paren > 0 || bracket > 0) continue;

				if (p == "<" && (in_impl || pending_kind != cpp::symbol_kind::unknown))
				{
					++angle;
					continue;
				}
				if (p == ">" && angle > 0)
				{
					--angle;
					continue;
				}
				if (angle > 0) continue;

				if (p == "::")
				{
					if (in_use && !use_path.empty()) use_path += "::";
					continue;
				}
				if (p == "!")
				{
					if (expect_macro_name) continue;
					continue;
				}
				if (p == "{")
				{
					if (in_use)
					{
						// e.g. `use crate::foo::{A, B};` — record prefix module
						if (imports_out && !use_path.empty())
						{
							if (use_path.ends_with("::")) use_path.resize(use_path.size() - 2);
							if (!use_path.empty()) imports_out->push_back({names.id(use_path), use_line, false});
						}
						(void)sc.skip_brace_body(feed);
						reset();
						continue;
					}
					if (in_impl)
					{
						scopes.emplace_back(impl_target, std::numeric_limits<size_t>::max());
						reset();
						continue;
					}
					if (pending_kind == cpp::symbol_kind::function)
					{
						const auto idx = emit(name_tok.text, cpp::symbol_kind::function, name_tok, true);
						const auto bm = sc.skip_brace_body(feed);
						if (idx < symbols.size())
						{
							symbols[idx].end_line = std::max(symbols[idx].line, bm.end_line);
							symbols[idx].complexity = bm.complexity;
							symbols[idx].max_nesting = bm.max_nesting;
						}
						reset();
						continue;
					}
					if (pending_kind == cpp::symbol_kind::module_type ||
					    pending_kind == cpp::symbol_kind::struct_type ||
					    pending_kind == cpp::symbol_kind::enum_type ||
					    pending_kind == cpp::symbol_kind::trait_type ||
					    pending_kind == cpp::symbol_kind::union_type)
					{
						const auto idx = emit(name_tok.text, pending_kind, name_tok, true);
						const auto is_container = pending_kind == cpp::symbol_kind::module_type ||
						                          pending_kind == cpp::symbol_kind::trait_type;
						if (is_container)
						{
							scopes.emplace_back(std::string(name_tok.text), idx);
						}
						else
						{
							const auto bm = sc.skip_brace_body(feed);
							if (idx < symbols.size()) symbols[idx].end_line = std::max(symbols[idx].line, bm.end_line);
						}
						reset();
						continue;
					}
					if (pending_kind == cpp::symbol_kind::macro)
					{
						const auto idx = emit(name_tok.text, cpp::symbol_kind::macro, name_tok, true);
						const auto bm = sc.skip_brace_body(feed);
						if (idx < symbols.size()) symbols[idx].end_line = std::max(symbols[idx].line, bm.end_line);
						reset();
						continue;
					}
					// Any other block (const/static initializer, macro call)
					(void)sc.skip_brace_body(feed);
					reset();
					continue;
				}
				if (p == "}")
				{
					if (!scopes.empty())
					{
						const auto idx = scopes.back().second;
						if (idx < symbols.size()) symbols[idx].end_line = std::max(symbols[idx].line, t.line);
						scopes.pop_back();
					}
					reset();
					continue;
				}
				if (p == ";")
				{
					if (in_use && imports_out && !use_path.empty())
					{
						imports_out->push_back({names.id(use_path), use_line, false});
					}
					else if (pending_kind == cpp::symbol_kind::module_type && !name_tok.text.empty())
					{
						emit(name_tok.text, cpp::symbol_kind::module_type, name_tok, false);
						// angled=true marks a Rust `mod child;` tree declaration (distinct from `use` imports).
						if (imports_out) imports_out->push_back({names.id(name_tok.text), name_tok.line, true});
					}
					else if (pending_kind != cpp::symbol_kind::unknown && !name_tok.text.empty())
					{
						const bool is_def = pending_kind == cpp::symbol_kind::struct_type ||
						                    pending_kind == cpp::symbol_kind::type_alias ||
						                    pending_kind == cpp::symbol_kind::variable;
						emit(name_tok.text, pending_kind, name_tok, is_def);
					}
					reset();
					continue;
				}
				continue;
			}

			if (paren > 0 || bracket > 0 || angle > 0 || t.kind != tok_kind::ident) continue;

			if (in_use)
			{
				if (t.text == "as") continue;
				use_path += t.text;
				continue;
			}

			if (in_impl)
			{
				if (t.text == "for")
				{
					saw_for_in_impl = true;
					impl_target.clear();
					continue;
				}
				if (t.text == "where")
				{
					// Done capturing target type; wait for '{'
					continue;
				}
				if (!is_rust_keyword(t.text) && (saw_for_in_impl || impl_target.empty()))
				{
					impl_target = std::string(t.text);
				}
				else if (!is_rust_keyword(t.text) && !saw_for_in_impl)
				{
					// Qualified path `crate::Foo`: keep last segment as scope name
					impl_target = std::string(t.text);
				}
				continue;
			}

			if (expect_name)
			{
				name_tok = t;
				expect_name = false;
				continue;
			}

			if (t.text == "fn") { pending_kind = cpp::symbol_kind::function; expect_name = true; }
			else if (t.text == "struct") { pending_kind = cpp::symbol_kind::struct_type; expect_name = true; }
			else if (t.text == "enum") { pending_kind = cpp::symbol_kind::enum_type; expect_name = true; }
			else if (t.text == "trait") { pending_kind = cpp::symbol_kind::trait_type; expect_name = true; }
			else if (t.text == "union") { pending_kind = cpp::symbol_kind::union_type; expect_name = true; }
			else if (t.text == "mod") { pending_kind = cpp::symbol_kind::module_type; expect_name = true; }
			else if (t.text == "type") { pending_kind = cpp::symbol_kind::type_alias; expect_name = true; }
			else if (t.text == "const" || t.text == "static")
			{
				if (pending_kind == cpp::symbol_kind::unknown)
				{
					pending_kind = cpp::symbol_kind::variable;
					expect_name = true;
				}
			}
			else if (t.text == "impl") { in_impl = true; saw_for_in_impl = false; impl_target.clear(); }
			else if (t.text == "use") { in_use = true; use_path.clear(); use_line = t.line; }
			else if (t.text == "macro_rules") { pending_kind = cpp::symbol_kind::macro; expect_name = true; expect_macro_name = true; }
		}

		const uint32_t eof_ln = sc.line();
		for (const auto& [_, idx] : scopes)
			if (idx < symbols.size() && symbols[idx].end_line < eof_ln) symbols[idx].end_line = eof_ln;

		return symbols;
	}

	// =========================================================================
	// C# (.cs) single-pass declaration & using parser
	// =========================================================================
	std::vector<cpp::symbol> parse_csharp(const std::string_view source, const uint32_t file, cpp::name_table& names,
	                                      std::vector<cpp::include_entry>* imports_out,
	                                      idx::file_token_collector* tokens_out)
	{
		std::vector<cpp::symbol> symbols;
		std::vector<std::pair<std::string, size_t>> scopes;
		std::string file_namespace;
		clike_scanner sc(source, code::source_lang::csharp);

		auto full_scope = [&]
		{
			std::string out = file_namespace;
			for (const auto& [name, _] : scopes)
			{
				if (name.empty()) continue;
				if (!out.empty()) out += '.';
				out += name;
			}
			return out;
		};

		auto emit = [&](const std::string_view name, const cpp::symbol_kind kind, const simple_tok& t,
		                const bool is_def) -> size_t
		{ return emit_symbol(symbols, names, file, full_scope(), name, kind, t, is_def); };

		auto feed = [&](const std::string_view id)
		{
			if (tokens_out && id.size() >= 2 && !is_csharp_keyword(id)) tokens_out->add_ident(id);
		};

		cpp::symbol_kind tag_kind = cpp::symbol_kind::unknown;
		bool expect_tag = false;
		bool in_using = false;
		bool in_base_or_where = false;
		bool saw_assign = false;
		bool saw_arrow = false;
		bool is_method = false;
		bool is_delegate = false;
		simple_tok tag_tok{};
		std::string ns_accum;
		std::string using_accum;
		uint32_t using_line = 0;
		simple_tok last_ident{};
		simple_tok method_tok{};
		int paren = 0;
		int bracket = 0;
		int angle = 0;
		int ident_count = 0;

		auto reset = [&]
		{
			tag_kind = cpp::symbol_kind::unknown;
			expect_tag = false;
			in_using = false;
			in_base_or_where = false;
			saw_assign = false;
			saw_arrow = false;
			is_method = false;
			is_delegate = false;
			tag_tok = {};
			ns_accum.clear();
			using_accum.clear();
			last_ident = {};
			method_tok = {};
			angle = 0;
			ident_count = 0;
		};

		for (auto t = sc.next(); t.kind != tok_kind::end; t = sc.next())
		{
			if (t.kind == tok_kind::ident) feed(t.text);

			if (t.kind == tok_kind::punct)
			{
				const auto p = t.text;
				if (p == "(")
				{
					if (paren == 0 && bracket == 0 && angle == 0 && !saw_assign && !saw_arrow && !in_base_or_where &&
					    tag_kind == cpp::symbol_kind::unknown && !last_ident.text.empty())
					{
						is_method = true;
						method_tok = last_ident;
					}
					++paren;
					continue;
				}
				if (p == ")") { if (paren > 0) --paren; continue; }
				if (p == "[") { ++bracket; continue; }
				if (p == "]") { if (bracket > 0) --bracket; continue; }
				if (paren > 0 || bracket > 0) continue;

				if (p == "<" && !saw_assign && !saw_arrow) { ++angle; continue; }
				if (p == ">" && angle > 0) { --angle; continue; }
				if (angle > 0) continue;

				if (p == ".")
				{
					if (tag_kind == cpp::symbol_kind::name_space && !ns_accum.empty()) ns_accum += '.';
					else if (in_using && !using_accum.empty()) using_accum += '.';
					continue;
				}
				if (p == "=>") { saw_arrow = true; continue; }
				if (p == "=") { saw_assign = true; continue; }
				if (p == ":") { in_base_or_where = true; continue; }

				if (p == "{")
				{
					if (tag_kind == cpp::symbol_kind::name_space)
					{
						const auto idx = emit(ns_accum, cpp::symbol_kind::name_space, tag_tok, true);
						scopes.emplace_back(ns_accum, idx);
						reset();
						continue;
					}
					if (tag_kind == cpp::symbol_kind::class_type || tag_kind == cpp::symbol_kind::struct_type ||
					    tag_kind == cpp::symbol_kind::interface_type || tag_kind == cpp::symbol_kind::enum_type)
					{
						const auto idx = emit(tag_tok.text, tag_kind, tag_tok, true);
						if (tag_kind == cpp::symbol_kind::enum_type)
						{
							const auto bm = sc.skip_brace_body(feed);
							if (idx < symbols.size()) symbols[idx].end_line = std::max(symbols[idx].line, bm.end_line);
						}
						else
						{
							scopes.emplace_back(std::string(tag_tok.text), idx);
						}
						reset();
						continue;
					}
					if (is_method && !method_tok.text.empty())
					{
						const auto idx = emit(method_tok.text, cpp::symbol_kind::function, method_tok, true);
						const auto bm = sc.skip_brace_body(feed);
						if (idx < symbols.size())
						{
							symbols[idx].end_line = std::max(symbols[idx].line, bm.end_line);
							symbols[idx].complexity = bm.complexity;
							symbols[idx].max_nesting = bm.max_nesting;
						}
						reset();
						continue;
					}
					if (!saw_assign && !saw_arrow && !last_ident.text.empty() && ident_count >= 1 && !scopes.empty())
					{
						// Property: `public int Count { get; set; }`
						const auto idx = emit(last_ident.text, cpp::symbol_kind::property, last_ident, true);
						const auto bm = sc.skip_brace_body(feed);
						if (idx < symbols.size())
						{
							symbols[idx].end_line = std::max(symbols[idx].line, bm.end_line);
							symbols[idx].complexity = bm.complexity;
							symbols[idx].max_nesting = bm.max_nesting;
						}
						reset();
						continue;
					}
					(void)sc.skip_brace_body(feed);
					reset();
					continue;
				}
				if (p == "}")
				{
					if (!scopes.empty())
					{
						const auto idx = scopes.back().second;
						if (idx < symbols.size()) symbols[idx].end_line = std::max(symbols[idx].line, t.line);
						scopes.pop_back();
					}
					reset();
					continue;
				}
				if (p == ";")
				{
					if (tag_kind == cpp::symbol_kind::name_space && !ns_accum.empty())
					{
						// C# 10 file-scoped namespace: `namespace Foo.Bar;`
						emit(ns_accum, cpp::symbol_kind::name_space, tag_tok, true);
						file_namespace = ns_accum;
					}
					else if (in_using && imports_out && !using_accum.empty())
					{
						imports_out->push_back({names.id(using_accum), using_line, false});
					}
					else if (tag_kind != cpp::symbol_kind::unknown && !tag_tok.text.empty())
					{
						// Positional record: `public record Foo(int X);`
						emit(tag_tok.text, tag_kind, tag_tok, true);
					}
					else if (is_delegate && !method_tok.text.empty())
					{
						emit(method_tok.text, cpp::symbol_kind::delegate_type, method_tok, true);
					}
					else if (is_method && !method_tok.text.empty())
					{
						emit(method_tok.text, cpp::symbol_kind::function, method_tok, saw_arrow);
					}
					else if (saw_arrow && !last_ident.text.empty())
					{
						emit(last_ident.text, cpp::symbol_kind::property, last_ident, true);
					}
					reset();
					continue;
				}
				continue;
			}

			if (paren > 0 || bracket > 0 || angle > 0 || t.kind != tok_kind::ident) continue;

			if (in_using)
			{
				if (t.text == "static" || t.text == "global") continue;
				if (!saw_assign) using_accum += t.text;
				continue;
			}

			if (tag_kind == cpp::symbol_kind::name_space)
			{
				if (ns_accum.empty()) tag_tok = t;
				ns_accum += t.text;
				continue;
			}

			if (expect_tag)
			{
				if (t.text == "class") { tag_kind = cpp::symbol_kind::class_type; continue; }
				if (t.text == "struct") { tag_kind = cpp::symbol_kind::struct_type; continue; }
				tag_tok = t;
				expect_tag = false;
				continue;
			}

			if (in_base_or_where || saw_assign || saw_arrow) continue;

			if (t.text == "namespace") { tag_kind = cpp::symbol_kind::name_space; ns_accum.clear(); }
			else if (t.text == "using" && ident_count == 0 && !is_method)
			{
				in_using = true;
				using_accum.clear();
				using_line = t.line;
			}
			else if (t.text == "class") { tag_kind = cpp::symbol_kind::class_type; expect_tag = true; }
			else if (t.text == "struct") { tag_kind = cpp::symbol_kind::struct_type; expect_tag = true; }
			else if (t.text == "record") { tag_kind = cpp::symbol_kind::struct_type; expect_tag = true; }
			else if (t.text == "interface") { tag_kind = cpp::symbol_kind::interface_type; expect_tag = true; }
			else if (t.text == "enum") { tag_kind = cpp::symbol_kind::enum_type; expect_tag = true; }
			else if (t.text == "delegate") { is_delegate = true; }
			else if (t.text == "where") { in_base_or_where = true; }
			else if (!is_csharp_keyword(t.text))
			{
				last_ident = t;
				++ident_count;
			}
		}

		const uint32_t eof_ln = sc.line();
		for (const auto& [_, idx] : scopes)
			if (idx < symbols.size() && symbols[idx].end_line < eof_ln) symbols[idx].end_line = eof_ln;
		return symbols;
	}

	// =========================================================================
	// TypeScript / JavaScript (.ts/.tsx/.js/.jsx) single-pass parser
	// =========================================================================
	std::vector<cpp::symbol> parse_typescript(const std::string_view source, const uint32_t file,
	                                          cpp::name_table& names, std::vector<cpp::include_entry>* imports_out,
	                                          idx::file_token_collector* tokens_out)
	{
		std::vector<cpp::symbol> symbols;
		std::vector<std::pair<std::string, size_t>> scopes;
		clike_scanner sc(source, code::source_lang::typescript);

		auto emit = [&](const std::string_view name, const cpp::symbol_kind kind, const simple_tok& t,
		                const bool is_def) -> size_t
		{ return emit_symbol(symbols, names, file, join_scope(scopes, "."), name, kind, t, is_def); };

		auto feed = [&](const std::string_view id)
		{
			if (tokens_out && id.size() >= 2 && !is_ts_keyword(id)) tokens_out->add_ident(id);
		};

		cpp::symbol_kind kind = cpp::symbol_kind::unknown;
		bool expect_name = false;
		bool in_import = false;
		bool saw_from = false;
		bool expect_require_lparen = false;
		bool in_require = false;
		bool is_method = false;
		bool saw_assign = false;
		simple_tok name_tok{};
		simple_tok last_ident{};
		int paren = 0;
		int bracket = 0;
		int angle = 0;

		auto reset = [&]
		{
			kind = cpp::symbol_kind::unknown;
			expect_name = false;
			in_import = false;
			saw_from = false;
			expect_require_lparen = false;
			in_require = false;
			is_method = false;
			saw_assign = false;
			name_tok = {};
			last_ident = {};
			angle = 0;
		};

		for (auto t = sc.next(); t.kind != tok_kind::end; t = sc.next())
		{
			if (t.kind == tok_kind::ident) feed(t.text);

			if (t.kind == tok_kind::string)
			{
				if (in_require && imports_out && t.text.size() >= 2)
				{
					const auto inner = t.text.substr(1, t.text.size() - 2);
					if (!inner.empty()) imports_out->push_back({names.id(inner), t.line, false});
					in_require = false;
				}
				else if (in_import && (saw_from || last_ident.text.empty()) && imports_out && t.text.size() >= 2)
				{
					const auto inner = t.text.substr(1, t.text.size() - 2);
					if (!inner.empty()) imports_out->push_back({names.id(inner), t.line, false});
					reset();
				}
				continue;
			}

			if (t.kind == tok_kind::punct)
			{
				const auto p = t.text;
				if (p == "(")
				{
					if (expect_require_lparen)
					{
						expect_require_lparen = false;
						in_require = true;
					}
					else if (paren == 0 && bracket == 0 && angle == 0 && !saw_assign && !scopes.empty() &&
					         kind == cpp::symbol_kind::unknown && !last_ident.text.empty())
					{
						is_method = true;
						name_tok = last_ident;
					}
					++paren;
					continue;
				}
				expect_require_lparen = false;
				if (p == ")") { if (paren > 0) --paren; in_require = false; continue; }
				if (p == "[") { ++bracket; continue; }
				if (p == "]") { if (bracket > 0) --bracket; continue; }
				if (paren > 0 || bracket > 0) continue;

				if (p == "<" && kind != cpp::symbol_kind::unknown) { ++angle; continue; }
				if (p == ">" && angle > 0) { --angle; continue; }
				if (angle > 0) continue;

				if (p == "=") { saw_assign = true; continue; }
				if (p == "{")
				{
					if (in_import)
					{
						(void)sc.skip_brace_body(feed);
						continue;
					}
					if (kind == cpp::symbol_kind::class_type || kind == cpp::symbol_kind::interface_type ||
					    kind == cpp::symbol_kind::name_space)
					{
						const auto idx = emit(name_tok.text, kind, name_tok, true);
						scopes.emplace_back(std::string(name_tok.text), idx);
						reset();
						continue;
					}
					if (kind == cpp::symbol_kind::enum_type || kind == cpp::symbol_kind::function || is_method)
					{
						const auto k = is_method ? cpp::symbol_kind::function : kind;
						const auto idx = emit(name_tok.text, k, name_tok, true);
						const auto bm = sc.skip_brace_body(feed);
						if (idx < symbols.size())
						{
							symbols[idx].end_line = std::max(symbols[idx].line, bm.end_line);
							if (k == cpp::symbol_kind::function)
							{
								symbols[idx].complexity = bm.complexity;
								symbols[idx].max_nesting = bm.max_nesting;
							}
						}
						reset();
						continue;
					}
					if (kind == cpp::symbol_kind::variable && !name_tok.text.empty() && saw_assign)
					{
						const auto idx = emit(name_tok.text, cpp::symbol_kind::function, name_tok, true);
						const auto bm = sc.skip_brace_body(feed);
						if (idx < symbols.size())
						{
							symbols[idx].end_line = std::max(symbols[idx].line, bm.end_line);
							symbols[idx].complexity = bm.complexity;
							symbols[idx].max_nesting = bm.max_nesting;
						}
						reset();
						continue;
					}
					(void)sc.skip_brace_body(feed);
					reset();
					continue;
				}
				if (p == "}")
				{
					if (!scopes.empty())
					{
						const auto idx = scopes.back().second;
						if (idx < symbols.size()) symbols[idx].end_line = std::max(symbols[idx].line, t.line);
						scopes.pop_back();
					}
					reset();
					continue;
				}
				if (p == ";")
				{
					if (kind == cpp::symbol_kind::type_alias && !name_tok.text.empty())
						emit(name_tok.text, cpp::symbol_kind::type_alias, name_tok, true);
					else if ((kind == cpp::symbol_kind::function || is_method) && !name_tok.text.empty())
						emit(name_tok.text, cpp::symbol_kind::function, name_tok, false);
					reset();
					continue;
				}
				continue;
			}

			if (paren > 0 || bracket > 0 || angle > 0 || t.kind != tok_kind::ident) continue;

			if (in_import)
			{
				if (t.text == "from") saw_from = true;
				continue;
			}

			if (expect_name)
			{
				name_tok = t;
				expect_name = false;
				continue;
			}

			if (t.text == "require")
			{
				expect_require_lparen = true;
				continue;
			}
			expect_require_lparen = false;

			if (t.text == "import") { in_import = true; saw_from = false; }
			else if (t.text == "function") { kind = cpp::symbol_kind::function; expect_name = true; }
			else if (t.text == "class") { kind = cpp::symbol_kind::class_type; expect_name = true; }
			else if (t.text == "interface") { kind = cpp::symbol_kind::interface_type; expect_name = true; }
			else if (t.text == "enum") { kind = cpp::symbol_kind::enum_type; expect_name = true; }
			else if (t.text == "type") { kind = cpp::symbol_kind::type_alias; expect_name = true; }
			else if (t.text == "namespace" || t.text == "module")
			{
				kind = cpp::symbol_kind::name_space;
				expect_name = true;
			}
			else if (t.text == "const" || t.text == "let")
			{
				if (scopes.empty()) { kind = cpp::symbol_kind::variable; expect_name = true; }
			}
			else if (!is_ts_keyword(t.text)) last_ident = t;
		}

		const uint32_t eof_ln = sc.line();
		for (const auto& [_, idx] : scopes)
			if (idx < symbols.size() && symbols[idx].end_line < eof_ln) symbols[idx].end_line = eof_ln;
		return symbols;
	}

	// =========================================================================
	// Python (.py) single-pass indentation-aware parser
	// =========================================================================
	std::vector<cpp::symbol> parse_python(const std::string_view source, const uint32_t file, cpp::name_table& names,
	                                      std::vector<cpp::include_entry>* imports_out,
	                                      idx::file_token_collector* tokens_out)
	{
		std::vector<cpp::symbol> symbols;
		struct py_scope
		{
			std::string name;
			int indent = 0;
			size_t sym_idx = std::numeric_limits<size_t>::max();
		};
		std::vector<py_scope> scopes;

		const size_t n = source.size();
		size_t pos = source.starts_with("\xEF\xBB\xBF") ? 3u : 0u;
		uint32_t line_no = 0;
		uint32_t last_code_line = 0;
		char in_triple = 0;

		auto close_scopes_at = [&](const int indent, const uint32_t end_line)
		{
			while (!scopes.empty() && scopes.back().indent >= indent)
			{
				const auto idx = scopes.back().sym_idx;
				if (idx < symbols.size()) symbols[idx].end_line = std::max(symbols[idx].line, end_line);
				scopes.pop_back();
			}
		};

		while (pos < n)
		{
			const size_t line_start = pos;
			const void* nl = std::memchr(source.data() + pos, '\n', n - pos);
			const size_t line_end = nl ? static_cast<size_t>(static_cast<const char*>(nl) - source.data()) : n;
			const std::string_view raw = source.substr(line_start, line_end - line_start);
			pos = line_end < n ? line_end + 1 : n;

			// Scan line for triple-quote transitions and identifier reverse-index tokens
			bool code_on_line = false;
			size_t i = 0;
			int indent = 0;
			if (!in_triple)
			{
				while (i < raw.size() && (raw[i] == ' ' || raw[i] == '\t'))
				{
					indent += raw[i] == '\t' ? 4 : 1;
					++i;
				}
			}

			const size_t first_non_space = i;
			// Feed reverse-index tokens & track triple-quoted docstrings
			for (size_t j = i; j < raw.size();)
			{
				const char c = raw[j];
				if (in_triple)
				{
					if (c == in_triple && j + 2 < raw.size() && raw[j + 1] == in_triple && raw[j + 2] == in_triple)
					{
						in_triple = 0;
						j += 3;
					}
					else ++j;
					continue;
				}
				if (c == '#') break;
				if ((c == '"' || c == '\'') && j + 2 < raw.size() && raw[j + 1] == c && raw[j + 2] == c)
				{
					in_triple = c;
					j += 3;
					continue;
				}
				if (c == '"' || c == '\'')
				{
					const char q = c;
					++j;
					while (j < raw.size())
					{
						if (raw[j] == '\\' && j + 1 < raw.size()) j += 2;
						else if (raw[j] == q) { ++j; break; }
						else ++j;
					}
					code_on_line = true;
					continue;
				}
				if (is_id_start(c))
				{
					const size_t s0 = j++;
					while (j < raw.size() && is_id_char(raw[j])) ++j;
					const auto id = raw.substr(s0, j - s0);
					if (tokens_out && id.size() >= 2 && !is_python_keyword(id)) tokens_out->add_ident(id);
					code_on_line = true;
					continue;
				}
				if (c != ' ' && c != '\t' && c != '\r') code_on_line = true;
				++j;
			}

			if (code_on_line && !in_triple)
			{
				auto rest = raw.substr(first_non_space);
				if (rest.starts_with("class ") || rest.starts_with("def ") || rest.starts_with("async def "))
				{
					close_scopes_at(indent, last_code_line);
					const bool is_cls = rest.starts_with("class ");
					size_t kw_len = is_cls ? 6u : (rest.starts_with("async def ") ? 10u : 4u);
					while (kw_len < rest.size() && (rest[kw_len] == ' ' || rest[kw_len] == '\t')) ++kw_len;
					const size_t ns = kw_len;
					size_t ne = ns;
					while (ne < rest.size() && is_id_char(rest[ne])) ++ne;
					if (ne > ns)
					{
						const auto nm = rest.substr(ns, ne - ns);
						std::string sc_str;
						for (const auto& sc : scopes)
						{
							if (!sc_str.empty()) sc_str += '.';
							sc_str += sc.name;
						}
						cpp::symbol s;
						s.name = names.id(nm);
						s.scope = names.id(sc_str);
						s.file = file;
						s.offset = static_cast<uint32_t>(line_start + first_non_space + ns);
						s.line = line_no;
						s.end_line = line_no;
						s.column = static_cast<uint16_t>(std::min<size_t>(first_non_space + ns, 65535u));
						s.kind = is_cls ? cpp::symbol_kind::class_type : cpp::symbol_kind::function;
						s.flags = cpp::symbol_flag::definition;
						symbols.push_back(s);
						scopes.push_back({std::string(nm), indent, symbols.size() - 1});
					}
				}
				else if (imports_out && (rest.starts_with("import ") || rest.starts_with("from ")))
				{
					const size_t off = rest.starts_with("import ") ? 7u : 5u;
					size_t s0 = off;
					while (s0 < rest.size() && (rest[s0] == ' ' || rest[s0] == '\t' || rest[s0] == '.')) ++s0;
					size_t s1 = s0;
					while (s1 < rest.size() && (is_id_char(rest[s1]) || rest[s1] == '.')) ++s1;
					if (s1 > s0) imports_out->push_back({names.id(rest.substr(s0, s1 - s0)), line_no, false});
				}
				else
				{
					close_scopes_at(indent, last_code_line);
					// Attribute Cognitive Complexity & nesting to the innermost enclosing Python function
					if (!scopes.empty())
					{
						const size_t fn_sym_idx = scopes.back().sym_idx;
						if (fn_sym_idx < symbols.size() && symbols[fn_sym_idx].kind == cpp::symbol_kind::function)
						{
							const int rel_indent = std::max(0, indent - scopes.back().indent - 4);
							const uint32_t nest = static_cast<uint32_t>(rel_indent / 4);
							auto add_cx = [&](const uint32_t delta, const uint32_t nlevel)
							{
								const uint32_t next_c =
									std::min<uint32_t>(65535u, static_cast<uint32_t>(symbols[fn_sym_idx].complexity) + delta);
								symbols[fn_sym_idx].complexity = static_cast<uint16_t>(next_c);
								if (nlevel > symbols[fn_sym_idx].max_nesting)
									symbols[fn_sym_idx].max_nesting = static_cast<uint8_t>(std::min<uint32_t>(nlevel, 255u));
							};
							if (rest.starts_with("elif ")) add_cx(1u, nest + 1u);
							else if (rest.starts_with("if ") || rest.starts_with("for ") || rest.starts_with("while ") ||
							         rest.starts_with("except") || rest.starts_with("match "))
								add_cx(1u + nest, nest + 1u);
						}
					}
				}
				last_code_line = line_no;
			}
			++line_no;
		}
		close_scopes_at(-1, last_code_line);
		return symbols;
	}

	void scan_identifiers(const code::source_lang lang, const std::string_view source,
	                      core::function_ref<void(std::string_view, uint32_t, uint32_t, uint32_t)> on_ident)
	{
		if (lang == code::source_lang::cpp)
		{
			cpp::lexer lex(source);
			for (auto t = lex.next(); t.type != cpp::token_type::end; t = lex.next())
				if (t.type == cpp::token_type::identifier) on_ident(t.text, t.offset, t.line, t.column);
			return;
		}
		if (lang == code::source_lang::python)
		{
			const size_t n = source.size();
			size_t pos = source.starts_with("\xEF\xBB\xBF") ? 3u : 0u;
			uint32_t line = 0;
			char in_triple = 0;
			while (pos < n)
			{
				const size_t ls = pos;
				const void* nl = std::memchr(source.data() + pos, '\n', n - pos);
				const size_t le = nl ? static_cast<size_t>(static_cast<const char*>(nl) - source.data()) : n;
				const std::string_view raw = source.substr(ls, le - ls);
				pos = le < n ? le + 1 : n;
				for (size_t j = 0; j < raw.size();)
				{
					const char c = raw[j];
					if (in_triple)
					{
						if (c == in_triple && j + 2 < raw.size() && raw[j + 1] == in_triple && raw[j + 2] == in_triple)
						{
							in_triple = 0;
							j += 3;
						}
						else ++j;
						continue;
					}
					if (c == '#') break;
					if ((c == '"' || c == '\'') && j + 2 < raw.size() && raw[j + 1] == c && raw[j + 2] == c)
					{
						in_triple = c;
						j += 3;
						continue;
					}
					if (c == '"' || c == '\'')
					{
						const char q = c;
						++j;
						while (j < raw.size())
						{
							if (raw[j] == '\\' && j + 1 < raw.size()) j += 2;
							else if (raw[j] == q) { ++j; break; }
							else ++j;
						}
						continue;
					}
					if (is_id_start(c))
					{
						const size_t s0 = j++;
						while (j < raw.size() && is_id_char(raw[j])) ++j;
						on_ident(raw.substr(s0, j - s0), static_cast<uint32_t>(ls + s0), line,
						         static_cast<uint32_t>(s0));
						continue;
					}
					++j;
				}
				++line;
			}
			return;
		}

		// Rust, C#, TypeScript/JS
		clike_scanner sc(source, lang);
		for (auto t = sc.next(); t.kind != tok_kind::end; t = sc.next())
			if (t.kind == tok_kind::ident) on_ident(t.text, t.offset, t.line, t.col);
	}
}
