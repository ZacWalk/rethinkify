// cpp_index.cpp — Declaration parser and symbol table

#include "pch.h"
#include "cpp_index.h"
#include "lang_parsers.h"

namespace cpp
{
	std::string_view to_string(const symbol_kind kind)
	{
		switch (kind)
		{
		case symbol_kind::name_space: return "namespace";
		case symbol_kind::class_type: return "class";
		case symbol_kind::struct_type: return "struct";
		case symbol_kind::union_type: return "union";
		case symbol_kind::enum_type: return "enum";
		case symbol_kind::enumerator: return "enumerator";
		case symbol_kind::function: return "function";
		case symbol_kind::variable: return "variable";
		case symbol_kind::type_alias: return "alias";
		case symbol_kind::concept_type: return "concept";
		case symbol_kind::macro: return "macro";
		case symbol_kind::trait_type: return "trait";
		case symbol_kind::interface_type: return "interface";
		case symbol_kind::module_type: return "module";
		case symbol_kind::property: return "property";
		case symbol_kind::delegate_type: return "delegate";
		default: return "unknown";
		}
	}

	namespace
	{
		__forceinline uint64_t fnv1a_str(const std::string_view s) noexcept
		{
			uint64_t h = 14695981039346656037ull;
			for (const char c : s)
			{
				h ^= static_cast<uint8_t>(c);
				h *= 1099511628211ull;
			}
			return h;
		}
	}

	name_table::name_table()
	{
		// ID 0 is the empty string: offsets [0, 0)
		_offsets.push_back(0);
		_offsets.push_back(0);
		_slots.assign(64, 0);
	}

	void name_table::reserve(const size_t string_count, const size_t total_bytes)
	{
		_blob.reserve(total_bytes);
		_offsets.reserve(string_count + 2);
		size_t cap = 64;
		while (cap * 7 < (string_count + 1) * 10) cap <<= 1;
		if (cap > _slots.size()) rehash(cap);
	}

	void name_table::shrink_to_fit()
	{
		_blob.shrink_to_fit();
		_offsets.shrink_to_fit();
	}

	size_t name_table::byte_size() const noexcept
	{
		return _blob.capacity() + _offsets.capacity() * sizeof(uint32_t) + _slots.capacity() * sizeof(uint32_t);
	}

	void name_table::rehash(const size_t new_slot_count)
	{
		std::vector<uint32_t> next(new_slot_count, 0);
		const size_t mask = new_slot_count - 1;
		const uint32_t count = static_cast<uint32_t>(size());
		for (uint32_t id = 1; id < count; ++id)
		{
			const auto sv = text(id);
			size_t slot = static_cast<size_t>(fnv1a_str(sv)) & mask;
			while (next[slot] != 0) slot = (slot + 1) & mask;
			next[slot] = id;
		}
		_slots.swap(next);
	}

	uint32_t name_table::id(const std::string_view sv)
	{
		if (sv.empty()) return 0;

		if (size() * 10 >= _slots.size() * 7) rehash(_slots.size() << 1);

		const size_t mask = _slots.size() - 1;
		size_t slot = static_cast<size_t>(fnv1a_str(sv)) & mask;
		while (const uint32_t existing = _slots[slot])
		{
			if (text(existing) == sv) return existing;
			slot = (slot + 1) & mask;
		}

		const uint32_t next_id = static_cast<uint32_t>(size());
		_blob.append(sv);
		_offsets.push_back(static_cast<uint32_t>(_blob.size()));
		_slots[slot] = next_id;
		return next_id;
	}

	uint32_t name_table::find(const std::string_view sv) const
	{
		if (sv.empty() || _slots.empty()) return 0;
		const size_t mask = _slots.size() - 1;
		size_t slot = static_cast<size_t>(fnv1a_str(sv)) & mask;
		while (const uint32_t existing = _slots[slot])
		{
			if (text(existing) == sv) return existing;
			slot = (slot + 1) & mask;
		}
		return 0;
	}

	std::string_view name_table::text(const uint32_t id) const
	{
		if (id == 0 || id + 1 >= _offsets.size()) return "";
		const uint32_t lo = _offsets[id];
		const uint32_t hi = _offsets[id + 1];
		return hi == lo ? std::string_view("") : std::string_view(_blob.data() + lo, hi - lo);
	}

	namespace
	{
		// A parenthesis after one of these is an attribute or an operator, never a
		// parameter list, so it must not name a function
		bool is_transparent_call(const std::string_view name)
		{
			static constexpr std::string_view words[] = {
				"alignas", "alignof",  "decltype", "noexcept", "sizeof", "static_assert", "explicit",
				"throw",   "requires", "if",       "while",    "switch", "for",           "return",
			};

			return name.starts_with("__") || std::ranges::find(words, name) != std::end(words);
		}

		struct scope_entry
		{
			std::string name; // empty for anonymous or transparent scopes
			symbol_kind kind = symbol_kind::unknown;
			int depth = 0; // brace depth the body opened at
			size_t symbol_index = std::numeric_limits<size_t>::max();
			bool is_typedef = false;
			std::string typedef_tag;
		};

		// Looks ahead past attributes, alignas/__declspec and 'final' to see whether a tag body ('{' or ':') follows.
		// Stops immediately on '(' unless preceded by an attribute/transparent macro, so `struct Foo create() {}`
		// is never mistaken for a class definition.
		bool lookahead_is_tag_definition(lexer la)
		{
			int depth = 0;
			int ident_count = 0;
			bool allow_paren = false;
			for (int steps = 0; steps < 32; ++steps)
			{
				const auto tok = la.next();
				if (tok.type == token_type::end) return false;
				if (tok.type == token_type::comment || tok.in_directive) continue;
				if (tok.is_punct("["))
				{
					++depth;
					allow_paren = false;
					continue;
				}
				if (tok.is_punct("("))
				{
					if (depth == 0 && !allow_paren) return false;
					++depth;
					allow_paren = false;
					continue;
				}
				if (tok.is_punct(")") || tok.is_punct("]"))
				{
					if (depth > 0) --depth;
					continue;
				}
				if (depth > 0) continue;
				if (tok.is_punct("{") || tok.is_punct(":")) return true;
				if (tok.is_punct(";") || tok.is_punct("=") || tok.is_punct(",") || tok.is_punct("}")) return false;
				if (tok.type == token_type::identifier)
				{
					if (is_transparent_call(tok.text) || tok.kw == keyword::alignas_)
					{
						allow_paren = true;
						continue;
					}
					allow_paren = false;
					if (tok.text == "final") continue;
					if (++ident_count > 2) return false;
				}
				else allow_paren = false;
			}
			return false;
		}

		class declaration_parser
		{
		public:
			declaration_parser(const std::string_view source, const uint32_t file, name_table& names,
			                   std::vector<include_entry>* includes_out = nullptr,
			                   idx::file_token_collector* tokens_out = nullptr) :
				_lex(source), _names(names), _file(file), _includes_out(includes_out), _tokens_out(tokens_out)
			{
			}

			std::vector<symbol> run()
			{
				uint32_t last_line = 0;
				for (auto t = _lex.next(); t.type != token_type::end; t = _lex.next())
				{
					last_line = t.line;
					if (t.type == token_type::comment) continue;
					if (_tokens_out && t.type == token_type::identifier && t.kw == keyword::none)
						_tokens_out->add_ident(t.text);

					if (t.in_directive) directive_token(t);
					else
					{
						_in_angled_include = false;
						code_token(t);
					}
				}

				// Any unclosed scope (e.g. half-typed file) extends to the last token's line.
				for (const auto& s : _scopes)
					if (s.symbol_index < _symbols.size() && _symbols[s.symbol_index].end_line < last_line)
						_symbols[s.symbol_index].end_line = last_line;

				return std::move(_symbols);
			}

		private:
			size_t emit(const std::string_view name, const std::string_view extra_scope, const symbol_kind kind,
			            const uint32_t offset, const uint32_t line, const uint32_t column, const uint8_t flags)
			{
				if (name.empty()) return std::numeric_limits<size_t>::max();

				symbol s;
				s.name = _names.id(name);
				s.scope = _names.id(scope_text(extra_scope));
				s.file = _file;
				s.offset = offset;
				s.line = line;
				s.end_line = line;
				s.column = static_cast<uint16_t>(std::min<uint32_t>(column, 65535u));
				s.kind = kind;
				s.flags = flags | (in_alternative_branch() ? symbol_flag::alternative_branch : symbol_flag::none);
				_symbols.push_back(s);
				return _symbols.size() - 1;
			}

			[[nodiscard]] bool in_alternative_branch() const
			{
				return std::ranges::any_of(_conditionals, [](const bool alternative) { return alternative; });
			}

			[[nodiscard]] std::string scope_text(const std::string_view extra) const
			{
				std::string out;

				for (const auto& scope : _scopes)
				{
					if (scope.name.empty()) continue;

					if (!out.empty()) out += "::";

					out += scope.name;
				}

				if (!extra.empty())
				{
					if (!out.empty()) out += "::";

					out += extra;
				}

				return out;
			}

			[[nodiscard]] symbol_kind enclosing_kind() const
			{
				return _scopes.empty() ? symbol_kind::unknown : _scopes.back().kind;
			}

			//
			// Preprocessor
			//

			void directive_token(const token& t)
			{
				if (t.is_punct("#") && t.first_on_line)
				{
					_directive.clear();
					_directive_index = 0;
					_in_angled_include = false;
					_angled_include.clear();
					return;
				}

				++_directive_index;

				if (_directive_index == 1)
				{
					_directive = t.text;

					if (_directive == "if" || _directive == "ifdef" || _directive == "ifndef")
						_conditionals.push_back(false);
					else if (_directive == "else" || _directive == "elif")
					{
						if (!_conditionals.empty()) _conditionals.back() = true;
					}
					else if (_directive == "endif")
					{
						if (!_conditionals.empty()) _conditionals.pop_back();
					}

					return;
				}

				// The name is the only part of a macro worth indexing; its body is opaque
				if (_directive_index == 2 && _directive == "define" && t.type == token_type::identifier)
				{
					emit(t.text, {}, symbol_kind::macro, t.offset, t.line, t.column, symbol_flag::definition);
					return;
				}

				if (_includes_out && _directive == "include")
				{
					if (_directive_index == 2 && t.type == token_type::string && t.text.size() >= 2 &&
					    t.text.front() == '"' && t.text.back() == '"')
					{
						const auto inner = t.text.substr(1, t.text.size() - 2);
						if (!inner.empty()) _includes_out->push_back({_names.id(inner), t.line, false});
					}
					else if (_directive_index == 2 && t.is_punct("<"))
					{
						_in_angled_include = true;
						_angled_include.clear();
						_angled_include_line = t.line;
					}
					else if (_in_angled_include)
					{
						if (t.is_punct(">"))
						{
							if (!_angled_include.empty())
								_includes_out->push_back({_names.id(_angled_include), _angled_include_line, true});
							_in_angled_include = false;
							_angled_include.clear();
						}
						else _angled_include += t.text;
					}
				}
			}

			//
			// Declarations
			//

			void reset_declaration()
			{
				_pending.clear();
				_qualifier.clear();
				_tag_name.clear();
				_alias_name.clear();
				_typedef_tag.clear();
				_tag_kind = symbol_kind::unknown;
				_expect_tag_name = false;
				_in_base_clause = false;
				_is_function = false;
				_seen_assign = false;
				_using = false;
				_typedef = false;
				_concept = false;
				_extern_linkage = false;
				_pending_tilde = false;
				_operator_pending = false;
				_operator_pair.clear();
				_access_specifier = false;
				_in_ctor_initializers = false;
				_expect_initializer = false;
				_in_requires = false;
				_requires_expr_brace = false;
				_after_arrow = false;
				_token_count = 0;
			}

			void set_pending(const std::string_view text, const uint32_t offset, const uint32_t line,
			                 const uint32_t column)
			{
				_pending = text;
				_pending_offset = offset;
				_pending_line = line;
				_pending_column = column;
			}

			void code_token(const token& t)
			{
				if (_paren == 0 && _bracket == 0) ++_token_count;

				// Only the name directly after '::' inherits the qualifier
				const auto after_scope = _after_scope_operator;
				_after_scope_operator = false;

				if (t.type == token_type::identifier) identifier_token(t, after_scope);
				else if (t.type == token_type::punct) punct_token(t);
				else if (t.type == token_type::string && _pending == "extern") _extern_linkage = true;
			}

			void identifier_token(const token& t, const bool after_scope)
			{
				if (_paren > 0 || _bracket > 0 || _angle > 0 || _seen_assign) return;

				if (_operator_pending)
				{
					_pending += ' ';
					_pending += t.text;
					_operator_pending = false;
					return;
				}

				if (t.kw != keyword::none)
				{
					if (t.kw == keyword::requires_)
					{
						if (_in_requires) _requires_expr_brace = true;
						else _in_requires = true;
						return;
					}
					// A declaration-starting keyword after a non-terminated macro call like HWY_BEFORE_NAMESPACE()
					// or JXL_FIELDS_NAME(ColorEncoding) starts a fresh declaration rather than being swallowed.
					const bool starts_decl = t.kw == keyword::namespace_ || t.kw == keyword::template_ ||
					                         t.kw == keyword::typedef_ || t.kw == keyword::using_ ||
					                         t.kw == keyword::concept_ || t.kw == keyword::public_ ||
					                         t.kw == keyword::private_ || t.kw == keyword::protected_ ||
					                         t.kw == keyword::extern_ || t.kw == keyword::static_ ||
					                         t.kw == keyword::virtual_ || t.kw == keyword::inline_ ||
					                         t.kw == keyword::constexpr_ || t.kw == keyword::consteval_ ||
					                         t.kw == keyword::explicit_ || t.kw == keyword::friend_ ||
					                         (!_after_arrow && (t.kw == keyword::class_ || t.kw == keyword::struct_ ||
					                                            t.kw == keyword::union_ || t.kw == keyword::enum_));
					if (_is_function && starts_decl)
					{
						reset_declaration();
						keyword_token(t);
						return;
					}
					if (!_is_function) keyword_token(t);
					_after_arrow = false;
					return;
				}

				_after_arrow = false;
				if (_in_base_clause) return;

				// Skip attribute/alignment/declspec calls (e.g. struct __declspec(dllexport) Foo) before tag names.
				if (is_transparent_call(t.text)) return;

				if (_expect_tag_name)
				{
					if (_tag_name.empty())
					{
						_tag_offset = t.offset;
						_tag_line = t.line;
						_tag_column = t.column;
					}

					_tag_name += t.text;
					_expect_tag_name = false;
					set_pending(t.text, t.offset, t.line, t.column);
					return;
				}

				if (_tag_kind != symbol_kind::unknown && _tag_kind != symbol_kind::name_space)
				{
					if (t.text == "final" &&
					    (_tag_kind == symbol_kind::class_type || _tag_kind == symbol_kind::struct_type))
					{
						auto lookahead = _lex;
						auto next = lookahead.next();
						while (next.type == token_type::comment) next = lookahead.next();

						if (next.is_punct("{") || next.is_punct(":")) return;
					}

					// Export/visibility macros between 'class'/'struct' and the real tag name (e.g. class MY_API Foo {):
					// if a tag body '{' or ':' follows this identifier, the earlier token was a macro, so replace it.
					if (lookahead_is_tag_definition(_lex))
					{
						_tag_name = t.text;
						_tag_offset = t.offset;
						_tag_line = t.line;
						_tag_column = t.column;
						set_pending(t.text, t.offset, t.line, t.column);
						return;
					}

					// A second name declares an object or function using the tag as its type.
					_tag_kind = symbol_kind::unknown;
				}

				if (_using && _alias_name.empty()) _alias_name = t.text;

				if (_concept && _alias_name.empty()) _alias_name = t.text;

				if (_pending_tilde)
				{
					set_pending("~" + std::string(t.text), _pending_offset, _pending_line, _pending_column);
					_pending_tilde = false;
					return;
				}

				// 'std::vector<T> f()' declares f, not std::f
				if (!after_scope) _qualifier.clear();

				set_pending(t.text, t.offset, t.line, t.column);

				// An enumerator is simply the first name after '{' or ','
				if (enclosing_kind() == symbol_kind::enum_type && _after_enum_separator)
				{
					emit(t.text, {}, symbol_kind::enumerator, t.offset, t.line, t.column, symbol_flag::definition);
					_after_enum_separator = false;
				}
			}

			void keyword_token(const token& t)
			{
				switch (t.kw)
				{
				case keyword::namespace_:
					_tag_kind = symbol_kind::name_space;
					_expect_tag_name = true;
					break;
				case keyword::class_:
					if (_tag_kind != symbol_kind::enum_type) // 'enum class' keeps the enum kind
					{
						_tag_kind = symbol_kind::class_type;
						_expect_tag_name = true;
					}
					break;
				case keyword::struct_:
					if (_tag_kind != symbol_kind::enum_type)
					{
						_tag_kind = symbol_kind::struct_type;
						_expect_tag_name = true;
					}
					break;
				case keyword::union_:
					_tag_kind = symbol_kind::union_type;
					_expect_tag_name = true;
					break;
				case keyword::enum_:
					_tag_kind = symbol_kind::enum_type;
					_expect_tag_name = true;
					break;
				case keyword::template_: _skip_template_params = true; break;
				case keyword::operator_:
					set_pending("operator", t.offset, t.line, t.column);
					_operator_pending = true;
					break;
				case keyword::using_: _using = true; break;
				case keyword::typedef_: _typedef = true; break;
				case keyword::concept_: _concept = true; break;
				case keyword::public_:
				case keyword::private_:
				case keyword::protected_: _access_specifier = true; break;
				case keyword::extern_: set_pending("extern", t.offset, t.line, t.column); break;
				default: break;
				}
			}

			void punct_token(const token& t)
			{
				const auto p = t.text;

				// 'operator' takes the punctuation that follows it as part of its name
				if (_operator_pending)
				{
					if (!_operator_pair.empty())
					{
						if (p == _operator_pair)
						{
							_operator_pair.clear();
							_operator_pending = false;
						}

						return;
					}

					if (p == "(" || p == "[")
					{
						_pending += p == "(" ? "()" : "[]";
						_operator_pair = p == "(" ? ")" : "]";
						return;
					}

					_pending += p;
					_operator_pending = false;
					return;
				}

				if (p == "(")
				{
					if (_paren == 0 && _bracket == 0 && _angle == 0) open_paren();

					++_paren;
					return;
				}

				if (p == ")")
				{
					if (_paren > 0) --_paren;

					if (_paren == 0 && _in_ctor_initializers) _expect_initializer = false;

					return;
				}

				if (p == "[")
				{
					++_bracket;
					return;
				}

				if (p == "]")
				{
					if (_bracket > 0) --_bracket;

					return;
				}

				if (_paren > 0 || _bracket > 0) return;

				if (_skip_template_params)
				{
					if (p == "<")
					{
						++_angle;
						return;
					}

					if (p == ">")
					{
						if (_angle > 0 && --_angle == 0) _skip_template_params = false;

						return;
					}

					if (_angle > 0) return;
				}

				if (p == "<" && !_seen_assign && !_is_function && !_pending.empty())
				{
					++_angle;
					return;
				}

				if (_angle > 0)
				{
					if (p == ">") --_angle;

					return;
				}

				if (p == "{")
				{
					open_brace(t.line);
					return;
				}

				if (p == "}")
				{
					close_brace(t.line);
					return;
				}

				if (p == ";")
				{
					end_declaration();
					return;
				}

				if (p == ",")
				{
					if (enclosing_kind() == symbol_kind::enum_type)
					{
						_after_enum_separator = true;
						_seen_assign = false;
					}
					else if (_in_ctor_initializers) _expect_initializer = true;

					return;
				}

				// The initializer cannot rename its declaration or introduce a scope qualifier.
				if (_seen_assign) return;

				if (p == "->")
				{
					_after_arrow = true;
					return;
				}

				if (p == "::")
				{
					if (_in_base_clause) return;
					if (_expect_tag_name || (_tag_kind != symbol_kind::unknown && !_tag_name.empty()))
					{
						_tag_name += "::";
						_expect_tag_name = true;
					}
					else if (!_pending.empty())
					{
						if (!_qualifier.empty()) _qualifier += "::";

						_qualifier += _pending;
						_pending.clear();
						_after_scope_operator = true;
					}

					return;
				}

				if (p == "=")
				{
					_seen_assign = true;
					return;
				}

				if (p == ":")
				{
					if (_access_specifier) reset_declaration();
					else if (_is_function)
					{
						_in_ctor_initializers = true;
						_expect_initializer = true;
					}
					else if (_tag_kind != symbol_kind::unknown) _in_base_clause = true;

					_access_specifier = false;
					return;
				}

				if (p == "~")
				{
					_pending_tilde = true;
					_pending_offset = t.offset;
					_pending_line = t.line;
					_pending_column = t.column;
					return;
				}
			}

			void open_paren()
			{
				if (_is_function || _seen_assign || _pending.empty() || _tag_kind != symbol_kind::unknown) return;

				if (is_transparent_call(_pending))
				{
					_pending.clear();
					return;
				}

				_is_function = true;
				_func_name = _pending;
				_func_qualifier = _qualifier;
				_func_offset = _pending_offset;
				_func_line = _pending_line;
				_func_column = _pending_column;
			}

			void open_brace(const uint32_t brace_line)
			{
				++_depth;

				// C++20 requires-expression body: skip its block without treating it as a function/initializer body.
				if (_requires_expr_brace)
				{
					(void)skip_block(brace_line);
					_requires_expr_brace = false;
					_in_requires = false;
					return;
				}

				if (const auto tag = _tag_kind; tag != symbol_kind::unknown)
				{
					const bool was_typedef = _typedef && tag != symbol_kind::name_space;
					size_t idx = std::numeric_limits<size_t>::max();
					std::string bare_tag = _tag_name;
					if (!_tag_name.empty())
					{
						if (tag != symbol_kind::name_space)
						{
							if (const auto sep = _tag_name.rfind("::"); sep != std::string::npos)
							{
								const auto extra = std::string_view(_tag_name).substr(0, sep);
								const auto bare = std::string_view(_tag_name).substr(sep + 2);
								bare_tag = std::string(bare);
								idx = emit(bare, extra, tag, _tag_offset, _tag_line, _tag_column,
								           symbol_flag::definition);
							}
							else
							{
								idx = emit(_tag_name, {}, tag, _tag_offset, _tag_line, _tag_column,
								           symbol_flag::definition);
							}
						}
						else
						{
							idx = emit(_tag_name, {}, tag, _tag_offset, _tag_line, _tag_column, symbol_flag::definition);
						}
					}

					auto name = _tag_name;
					reset_declaration();
					push_scope(name, tag, idx, was_typedef, bare_tag);
					_after_enum_separator = tag == symbol_kind::enum_type;
					return;
				}

				// 'extern "C" { ... }' declares into the enclosing scope, so stay inside it
				if (_extern_linkage && _pending == "extern")
				{
					reset_declaration();
					push_scope({}, symbol_kind::unknown, std::numeric_limits<size_t>::max());
					return;
				}

				if (_is_function)
				{
					if (_in_ctor_initializers && _expect_initializer)
					{
						(void)skip_block(brace_line);
						_expect_initializer = false;
						return;
					}

					const auto idx = emit(_func_name, _func_qualifier, symbol_kind::function, _func_offset, _func_line,
					                      _func_column, symbol_flag::definition);
					const auto bm = skip_block(brace_line);
					if (idx < _symbols.size())
					{
						_symbols[idx].end_line = std::max(_symbols[idx].line, bm.end_line);
						_symbols[idx].complexity = bm.complexity;
						_symbols[idx].max_nesting = bm.max_nesting;
					}
					reset_declaration();
					return;
				}

				// Braced initializers are opaque, but their declaration still ends at ';'.
				(void)skip_block(brace_line);
				_seen_assign = true;
			}

			void push_scope(const std::string_view name, const symbol_kind kind, const size_t symbol_index,
			                const bool is_typedef = false, const std::string_view typedef_tag = {})
			{
				_scopes.push_back({std::string(name), kind, _depth, symbol_index, is_typedef, std::string(typedef_tag)});
			}

			void close_brace(const uint32_t brace_line)
			{
				if (_depth > 0) --_depth;

				bool restore_typedef = false;
				std::string typedef_tag;
				while (!_scopes.empty() && _scopes.back().depth > _depth)
				{
					const auto idx = _scopes.back().symbol_index;
					if (idx < _symbols.size()) _symbols[idx].end_line = std::max(_symbols[idx].line, brace_line);
					if (_scopes.back().is_typedef)
					{
						restore_typedef = true;
						typedef_tag = _scopes.back().typedef_tag;
					}
					_scopes.pop_back();
				}

				_after_enum_separator = enclosing_kind() == symbol_kind::enum_type;
				reset_declaration();
				if (restore_typedef)
				{
					_typedef = true;
					_typedef_tag = std::move(typedef_tag);
				}
			}

			void end_declaration()
			{
				if (_is_function && !_func_name.empty())
				{
					emit(_func_name, _func_qualifier, symbol_kind::function, _func_offset, _func_line, _func_column,
					     symbol_flag::none);
				}
				else if (_concept && !_alias_name.empty())
				{
					emit(_alias_name, {}, symbol_kind::concept_type, _pending_offset, _pending_line, _pending_column,
					     symbol_flag::definition);
				}
				else if (_using && _seen_assign && !_alias_name.empty())
				{
					emit(_alias_name, {}, symbol_kind::type_alias, _pending_offset, _pending_line, _pending_column,
					     symbol_flag::definition);
				}
				else if (_typedef && !_pending.empty())
				{
					// Avoid duplicate entry for `typedef struct Foo { ... } Foo;`, while indexing `typedef struct { ... } Bar;`
					if (_typedef_tag.empty() || _pending != _typedef_tag)
						emit(_pending, {}, symbol_kind::type_alias, _pending_offset, _pending_line, _pending_column,
						     symbol_flag::definition);
				}
				else if (!_using && !_typedef && _tag_kind == symbol_kind::unknown && !_pending.empty() &&
				         _token_count >= 2 && enclosing_kind() != symbol_kind::enum_type)
				{
					emit(_pending, _qualifier, symbol_kind::variable, _pending_offset, _pending_line, _pending_column,
					     symbol_flag::none);
				}

				reset_declaration();
			}

			block_metrics skip_block(const uint32_t open_line)
			{
				block_metrics bm;
				if (_tokens_out)
					bm = _lex.skip_brace_block([this](const std::string_view id) { _tokens_out->add_ident(id); });
				else bm = _lex.skip_brace_block({});

				if (_depth > 0) --_depth;
				bm.end_line = std::max(open_line, bm.end_line);
				return bm;
			}

			lexer _lex;
			name_table& _names;
			uint32_t _file = 0;
			std::vector<include_entry>* _includes_out = nullptr;
			idx::file_token_collector* _tokens_out = nullptr;
			std::vector<symbol> _symbols;
			std::vector<scope_entry> _scopes;
			std::vector<bool> _conditionals;

			int _depth = 0;
			int _paren = 0;
			int _bracket = 0;
			int _angle = 0;
			int _token_count = 0;

			std::string _directive;
			int _directive_index = 0;
			bool _in_angled_include = false;
			std::string _angled_include;
			uint32_t _angled_include_line = 0;

			std::string _pending;
			uint32_t _pending_offset = 0;
			uint32_t _pending_line = 0;
			uint32_t _pending_column = 0;

			std::string _qualifier;
			std::string _tag_name;
			uint32_t _tag_offset = 0;
			uint32_t _tag_line = 0;
			uint32_t _tag_column = 0;
			symbol_kind _tag_kind = symbol_kind::unknown;

			std::string _func_name;
			std::string _func_qualifier;
			uint32_t _func_offset = 0;
			uint32_t _func_line = 0;
			uint32_t _func_column = 0;

			std::string _alias_name;
			std::string _typedef_tag;
			std::string _operator_pair;

			bool _expect_tag_name = false;
			bool _in_base_clause = false;
			bool _is_function = false;
			bool _seen_assign = false;
			bool _using = false;
			bool _typedef = false;
			bool _concept = false;
			bool _extern_linkage = false;
			bool _pending_tilde = false;
			bool _operator_pending = false;
			bool _access_specifier = false;
			bool _in_ctor_initializers = false;
			bool _expect_initializer = false;
			bool _skip_template_params = false;
			bool _after_enum_separator = false;
			bool _after_scope_operator = false;
			bool _in_requires = false;
			bool _requires_expr_brace = false;
			bool _after_arrow = false;
		};
	}

	std::vector<symbol> parse_declarations(const std::string_view source, const uint32_t file, name_table& names,
	                                       std::vector<include_entry>* includes_out,
	                                       idx::file_token_collector* tokens_out, const code::source_lang lang)
	{
		switch (lang)
		{
		case code::source_lang::rust: return lang::parse_rust(source, file, names, includes_out, tokens_out);
		case code::source_lang::csharp: return lang::parse_csharp(source, file, names, includes_out, tokens_out);
		case code::source_lang::typescript:
			return lang::parse_typescript(source, file, names, includes_out, tokens_out);
		case code::source_lang::python: return lang::parse_python(source, file, names, includes_out, tokens_out);
		case code::source_lang::cpp:
		default:
		{
			declaration_parser parser(source, file, names, includes_out, tokens_out);
			return parser.run();
		}
		}
	}

	size_t frozen_data::byte_size() const noexcept
	{
		return names.byte_size() + files.byte_size() + file_langs.capacity() * sizeof(code::source_lang) +
		       symbols.capacity() * sizeof(symbol) + file_offsets.capacity() * sizeof(uint32_t) +
		       name_offsets.capacity() * sizeof(uint32_t) + name_indices.capacity() * sizeof(uint32_t) +
		       includes.capacity() * sizeof(include_entry) + include_offsets.capacity() * sizeof(uint32_t);
	}

	std::span<const symbol> frozen_data::file_symbols(const uint32_t file) const noexcept
	{
		if (file == 0 || file + 1 >= file_offsets.size()) return {};
		const uint32_t lo = file_offsets[file];
		const uint32_t hi = file_offsets[file + 1];
		return {symbols.data() + lo, hi - lo};
	}

	std::span<const include_entry> frozen_data::file_includes(const uint32_t file) const noexcept
	{
		if (file == 0 || file + 1 >= include_offsets.size()) return {};
		const uint32_t lo = include_offsets[file];
		const uint32_t hi = include_offsets[file + 1];
		return {includes.data() + lo, hi - lo};
	}

	std::string_view index::text_of_name(const uint32_t id) const
	{
		if (id == 0) return "";
		if ((id & overlay_bit) != 0) return _overlay_names.text(id & ~overlay_bit);
		return _frozen ? _frozen->names.text(id) : _overlay_names.text(id);
	}

	uint32_t index::add_file(const std::string_view path)
	{
		if (path.empty()) return 0;
		if (_frozen)
		{
			if (const uint32_t fid = _frozen->files.find(path); fid != 0) return fid;
		}
		const uint32_t oid = _overlay_files.id(path);
		return oid == 0 ? 0u : (oid | overlay_bit);
	}

	uint32_t index::find_file(const std::string_view path) const
	{
		if (path.empty()) return 0;
		if (_frozen)
		{
			if (const uint32_t fid = _frozen->files.find(path); fid != 0) return fid;
		}
		const uint32_t oid = _overlay_files.find(path);
		return oid == 0 ? 0u : (oid | overlay_bit);
	}

	std::string_view index::file_path(const uint32_t file) const
	{
		if (file == 0) return "";
		if ((file & overlay_bit) != 0) return _overlay_files.text(file & ~overlay_bit);
		return _frozen ? _frozen->files.text(file) : std::string_view("");
	}

	code::source_lang index::file_language(const uint32_t file) const
	{
		if (file == 0) return code::source_lang::none;
		if (const auto it = _overlay_langs.find(file); it != _overlay_langs.end()) return it->second;
		if ((file & overlay_bit) == 0 && _frozen && file < _frozen->file_langs.size()) return _frozen->file_langs[file];
		return code::language_of(file_path(file));
	}

	void index::update_file(const uint32_t file, const std::string_view source, code::source_lang lang)
	{
		if (file == 0) return;
		remove_file(file);

		if (lang == code::source_lang::none)
		{
			lang = code::language_of(file_path(file));
			if (lang == code::source_lang::none) lang = code::source_lang::cpp;
		}
		_overlay_langs[file] = lang;

		std::vector<include_entry> includes;
		auto parsed = parse_declarations(source, file, _overlay_names, &includes, nullptr, lang);
		_count += parsed.size();

		// Tag all overlay name/scope IDs with overlay_bit so they never collide with frozen IDs.
		for (auto& s : parsed)
		{
			const uint32_t raw_name = s.name;
			if (s.name != 0) s.name |= overlay_bit;
			if (s.scope != 0) s.scope |= overlay_bit;
			_overlay_by_name[raw_name].push_back(s);
		}
		for (auto& inc : includes)
			if (inc.name != 0) inc.name |= overlay_bit;

		_overlay_by_file[file] = std::move(parsed);
		if (!includes.empty()) _overlay_includes[file] = std::move(includes);
	}

	void index::remove_file(const uint32_t file)
	{
		if (file == 0) return;

		if ((file & overlay_bit) == 0 && _frozen && _overridden.insert(file).second)
		{
			const auto sp = _frozen->file_symbols(file);
			_count = _count >= sp.size() ? _count - sp.size() : 0;
		}

		_overlay_includes.erase(file);
		const auto found = _overlay_by_file.find(file);
		if (found == _overlay_by_file.end()) return;

		std::unordered_set<uint32_t> names;
		for (const auto& s : found->second) names.insert(s.name & ~overlay_bit);
		for (const auto raw_name : names)
		{
			if (const auto entries = _overlay_by_name.find(raw_name); entries != _overlay_by_name.end())
			{
				std::erase_if(entries->second, [file](const symbol& s) { return s.file == file; });
				if (entries->second.empty()) _overlay_by_name.erase(entries);
			}
		}

		_count = _count >= found->second.size() ? _count - found->second.size() : 0;
		_overlay_by_file.erase(found);
	}

	std::vector<symbol> index::find(const std::string_view name) const
	{
		std::vector<symbol> result;
		if (name.empty()) return result;

		if (_frozen)
		{
			if (const uint32_t nid = _frozen->names.find(name); nid != 0 && nid + 1 < _frozen->name_offsets.size())
			{
				const uint32_t lo = _frozen->name_offsets[nid];
				const uint32_t hi = _frozen->name_offsets[nid + 1];
				result.reserve(hi - lo);
				for (uint32_t i = lo; i < hi; ++i)
				{
					const auto& s = _frozen->symbols[_frozen->name_indices[i]];
					if (_overridden.empty() || !_overridden.contains(s.file)) result.push_back(s);
				}
			}
		}

		if (const uint32_t oid = _overlay_names.find(name); oid != 0)
		{
			if (const auto it = _overlay_by_name.find(oid); it != _overlay_by_name.end())
				result.insert(result.end(), it->second.begin(), it->second.end());
		}

		return result;
	}

	std::vector<symbol> index::in_file(const uint32_t file) const
	{
		if (file == 0) return {};
		if (const auto found = _overlay_by_file.find(file); found != _overlay_by_file.end()) return found->second;
		if ((file & overlay_bit) == 0 && _frozen && !_overridden.contains(file))
		{
			const auto sp = _frozen->file_symbols(file);
			return {sp.begin(), sp.end()};
		}
		return {};
	}

	std::vector<include_entry> index::includes_in_file(const uint32_t file) const
	{
		if (file == 0) return {};
		if (const auto found = _overlay_includes.find(file); found != _overlay_includes.end()) return found->second;
		if ((file & overlay_bit) == 0 && _frozen && !_overridden.contains(file))
		{
			const auto sp = _frozen->file_includes(file);
			return {sp.begin(), sp.end()};
		}
		return {};
	}

	std::vector<symbol> index::enclosing_symbols(const uint32_t file, const uint32_t line) const
	{
		std::span<const symbol> sp;
		if (const auto found = _overlay_by_file.find(file); found != _overlay_by_file.end()) sp = found->second;
		else if ((file & overlay_bit) == 0 && _frozen && !_overridden.contains(file)) sp = _frozen->file_symbols(file);
		if (sp.empty()) return {};

		std::vector<symbol> result;
		for (const auto& s : sp)
		{
			if (s.line > line) break;
			if (s.end_line > s.line && line <= s.end_line) result.push_back(s);
		}
		std::ranges::stable_sort(result, [](const symbol& a, const symbol& b)
		{
			const auto span_a = a.end_line - a.line;
			const auto span_b = b.end_line - b.line;
			return span_a > span_b;
		});
		return result;
	}

	std::vector<symbol> index::changed_symbols(const uint32_t file, const std::span<const int> changed_lines) const
	{
		if (changed_lines.empty()) return {};
		std::span<const symbol> sp;
		if (const auto found = _overlay_by_file.find(file); found != _overlay_by_file.end()) sp = found->second;
		else if ((file & overlay_bit) == 0 && _frozen && !_overridden.contains(file)) sp = _frozen->file_symbols(file);
		if (sp.empty()) return {};

		std::vector<symbol> result;
		for (const auto& s : sp)
		{
			if (s.kind == symbol_kind::name_space || s.kind == symbol_kind::enumerator) continue;
			const auto it = std::ranges::lower_bound(changed_lines, static_cast<int>(s.line));
			if (it != changed_lines.end() && *it <= static_cast<int>(s.end_line)) result.push_back(s);
		}
		return result;
	}

	size_t index::file_count() const
	{
		size_t n = _overlay_by_file.size();
		if (_frozen)
		{
			const uint32_t total = static_cast<uint32_t>(_frozen->files.size());
			for (uint32_t f = 1; f < total; ++f)
				if (!_overridden.contains(f) && !_frozen->file_symbols(f).empty()) ++n;
		}
		return n;
	}

	size_t index::byte_size() const noexcept
	{
		size_t total = _frozen ? _frozen->byte_size() : 0u;
		total += _overlay_names.byte_size() + _overlay_files.byte_size();
		for (const auto& [_, syms] : _overlay_by_file) total += syms.capacity() * sizeof(symbol);
		for (const auto& [_, incs] : _overlay_includes) total += incs.capacity() * sizeof(include_entry);
		return total;
	}

	std::string index::qualified_name(const symbol& s) const
	{
		const auto scope = scope_of(s);
		const auto name = name_of(s);
		if (scope.empty()) return std::string(name);
		const auto lang = file_language(s.file);
		const auto sep = (lang == code::source_lang::csharp || lang == code::source_lang::typescript ||
		                  lang == code::source_lang::python)
		                     ? "."
		                     : "::";
		return std::format("{}{}{}", scope, sep, name);
	}

	bool index::is_class_scope(const std::string_view scope) const
	{
		if (scope.empty()) return false;
		const auto sep_cpp = scope.rfind("::");
		const auto sep_dot = scope.rfind('.');
		std::string_view last = scope;
		if (sep_cpp != std::string_view::npos) last = scope.substr(sep_cpp + 2);
		else if (sep_dot != std::string_view::npos) last = scope.substr(sep_dot + 1);
		return std::ranges::any_of(find(last), [&](const symbol& s)
		{
			return (s.kind == symbol_kind::class_type || s.kind == symbol_kind::struct_type ||
			        s.kind == symbol_kind::union_type || s.kind == symbol_kind::trait_type ||
			        s.kind == symbol_kind::interface_type) &&
			       qualified_name(s) == scope;
		});
	}

	namespace
	{
		bool is_name_byte(const char c)
		{
			const auto u = static_cast<unsigned char>(c);
			return (u >= 'a' && u <= 'z') || (u >= 'A' && u <= 'Z') || (u >= '0' && u <= '9') || u == '_' || u >= 0x80;
		}
	}

	std::string qualifier_before(const std::string_view line, const size_t start, bool& member)
	{
		member = false;
		std::vector<std::string_view> parts;
		auto global = false;
		auto at = std::min(start, line.size());
		const auto skip_space = [&]
		{
			while (at > 0 && (line[at - 1] == ' ' || line[at - 1] == '\t')) --at;
		};

		for (;;)
		{
			skip_space();
			if (at < 2 || line[at - 1] != ':' || line[at - 2] != ':')
			{
				// Only the name nearest the caret can be a member: a::b.c is c of whatever b is
				if (parts.empty())
					member = (at >= 1 && line[at - 1] == '.') ||
					         (at >= 2 && line[at - 1] == '>' && line[at - 2] == '-');
				break;
			}
			at -= 2;
			skip_space();
			// A template's arguments name no scope of their own: list<int>::iterator is list's
			if (at > 0 && line[at - 1] == '>')
			{
				for (auto depth = 0; at > 0;)
				{
					const auto c = line[--at];
					if (c == '>') ++depth;
					else if (c == '<' && --depth == 0) break;
				}
				skip_space();
			}
			const auto end = at;
			while (at > 0 && is_name_byte(line[at - 1])) --at;
			if (at == end)
			{
				global = true;
				break;
			}
			parts.push_back(line.substr(at, end - at));
		}

		std::string result = global ? "::" : "";
		for (auto part = parts.rbegin(); part != parts.rend(); ++part)
		{
			if (!result.empty() && result != "::") result += "::";
			result += *part;
		}
		return result;
	}

	bool scope_matches(const std::string_view scope, const std::string_view qualifier)
	{
		if (qualifier.starts_with("::")) return scope == qualifier.substr(2);
		if (scope == qualifier) return true;
		return scope.size() > qualifier.size() + 2 && scope.ends_with(qualifier) &&
		       scope.substr(scope.size() - qualifier.size() - 2, 2) == "::";
	}

	namespace
	{
		// Fast zero-allocation reusable-buffer sequential reader with UTF-16 BOM decode fallback.
		bool read_file_reusable(const core::file_path& path, const size_t max_bytes, std::string& raw_buf,
		                        std::string& utf8_buf, std::string_view& out, uint64_t& bytes_out)
		{
			const auto handle = platform::open_file(path, platform::file_open_mode::sequential_scan);
			if (!handle) return false;
			const auto sz = handle->size();
			if (sz == 0 || sz > max_bytes) return false;

			raw_buf.resize(sz);
			uint32_t got = 0;
			while (got < sz)
			{
				const auto n = handle->read(reinterpret_cast<uint8_t*>(raw_buf.data()) + got, sz - got);
				if (n == 0) break;
				got += static_cast<uint32_t>(n);
			}
			raw_buf.resize(got);
			if (raw_buf.empty()) return false;
			bytes_out = got;

			const auto* bytes = reinterpret_cast<const uint8_t*>(raw_buf.data());
			if (raw_buf.size() >= 2 && ((bytes[0] == 0xFF && bytes[1] == 0xFE) || (bytes[0] == 0xFE && bytes[1] == 0xFF)))
			{
				const bool be = bytes[0] == 0xFE;
				utf8_buf.clear();
				utf8_buf.reserve(raw_buf.size());
				for (size_t i = 2; i + 1 < raw_buf.size(); i += 2)
				{
					const uint16_t u = be ? static_cast<uint16_t>((bytes[i] << 8) | bytes[i + 1])
					                      : static_cast<uint16_t>(bytes[i] | (bytes[i + 1] << 8));
					if (u < 0x80) utf8_buf.push_back(static_cast<char>(u));
					else if (u < 0x800)
					{
						utf8_buf.push_back(static_cast<char>(0xC0 | (u >> 6)));
						utf8_buf.push_back(static_cast<char>(0x80 | (u & 0x3F)));
					}
					else
					{
						utf8_buf.push_back(static_cast<char>(0xE0 | (u >> 12)));
						utf8_buf.push_back(static_cast<char>(0x80 | ((u >> 6) & 0x3F)));
						utf8_buf.push_back(static_cast<char>(0x80 | (u & 0x3F)));
					}
				}
				out = utf8_buf;
				return true;
			}
			out = raw_buf;
			return true;
		}

		struct parsed_shard
		{
			name_table names;
			uint64_t bytes_read = 0;
			struct file_result
			{
				size_t path_index = 0;
				uint64_t modified = 0;
				std::vector<symbol> symbols;
				std::vector<include_entry> includes;
				std::vector<uint64_t> idents;
				std::vector<uint32_t> trigrams;
			};
			std::vector<file_result> files;
		};
	}

	index::parallel_result index::build_parallel(const std::span<const core::file_path> paths,
	                                             const size_t max_file_bytes,
	                                             std::unordered_map<core::file_path, uint64_t, core::ihash>* mtimes_out,
	                                             const bool build_reverse_index)
	{
		using clock = std::chrono::steady_clock;
		const auto ms = [](const clock::duration d)
		{ return std::chrono::duration<double, std::milli>(d).count(); };

		parallel_result out;
		out.cpp = std::make_shared<index>();
		if (paths.empty()) return out;

		const auto hw = std::thread::hardware_concurrency();
		const size_t workers = paths.size() < 32 ? 1u : std::clamp<size_t>(hw ? hw : 4u, 2u, 12u);

		// Parallel work-stealing shards: each thread opens (sequential_scan), reads into ONE reusable flat buffer,
		// lexes declarations + #includes + reverse-index tokens with zero locks and zero per-file buffer churn.
		// On Windows NTFS this also parallelizes synchronous CreateFileW metadata opens across all cores!
		std::vector<parsed_shard> shards(workers);
		std::atomic<size_t> cursor{0};

		const auto t0 = clock::now();
		auto run_worker = [&](const size_t w)
		{
			auto& shard = shards[w];
			shard.files.reserve(paths.size() / workers + 16);
			idx::file_token_collector collector;
			std::string raw_buf;
			std::string utf8_buf;
			raw_buf.reserve(128 * 1024);

			for (;;)
			{
				// Claim small batches of 8 files at a time to eliminate atomic contention
				const size_t start = cursor.fetch_add(8, std::memory_order_relaxed);
				if (start >= paths.size()) break;
				const size_t end = std::min(start + 8, paths.size());

				for (size_t idx = start; idx < end; ++idx)
				{
					const auto& path = paths[idx];
					const uint64_t mtime = mtimes_out ? platform::file_attributes(path).modified : 0u;
					std::string_view src;
					uint64_t nbytes = 0;
					if (!read_file_reusable(path, max_file_bytes, raw_buf, utf8_buf, src, nbytes))
					{
						if (mtimes_out) shard.files.push_back({idx, mtime, {}, {}, {}, {}});
						continue;
					}
					shard.bytes_read += nbytes;

					const auto lang = code::language_of(path.str());
					const auto eff_lang = lang == code::source_lang::none ? code::source_lang::cpp : lang;

					std::vector<include_entry> incs;
					std::vector<symbol> syms;
					if (build_reverse_index)
					{
						collector.reset();
						syms = parse_declarations(src, 0, shard.names, &incs, &collector, eff_lang);
						collector.extract_trigrams(src);
						collector.finish_file();
						shard.files.push_back(
							{idx, mtime, std::move(syms), std::move(incs),
						     std::vector<uint64_t>(collector.idents().begin(), collector.idents().end()),
						     std::vector<uint32_t>(collector.trigrams().begin(), collector.trigrams().end())});
					}
					else
					{
						syms = parse_declarations(src, 0, shard.names, &incs, nullptr, eff_lang);
						shard.files.push_back({idx, mtime, std::move(syms), std::move(incs), {}, {}});
					}
				}
			}
		};

		if (workers == 1)
		{
			run_worker(0);
		}
		else
		{
			std::vector<std::thread> threads;
			threads.reserve(workers);
			for (size_t w = 0; w < workers; ++w) threads.emplace_back(run_worker, w);
			for (auto& t : threads) t.join();
		}
		out.io_parse_ms = ms(clock::now() - t0);

		// Build compact frozen_data CSR snapshot: ONE contiguous symbol vector, ONE contiguous include vector,
		// ONE contiguous name_table arena, and 4-byte CSR name_indices (zero duplicate symbols, zero hash nodes).
		const auto t1 = clock::now();
		auto frozen = std::make_shared<frozen_data>();

		size_t total_syms = 0;
		size_t total_incs = 0;
		size_t est_names = 0;
		size_t total_path_bytes = 0;
		for (const auto& p : paths) total_path_bytes += p.str().size();
		for (const auto& s : shards)
		{
			out.total_bytes += s.bytes_read;
			est_names += s.names.size();
			for (const auto& fr : s.files)
			{
				total_syms += fr.symbols.size();
				total_incs += fr.includes.size();
			}
		}

		frozen->files.reserve(paths.size(), total_path_bytes);
		frozen->file_langs.resize(paths.size() + 1, code::source_lang::none);
		for (size_t i = 0; i < paths.size(); ++i)
		{
			const uint32_t fid = frozen->files.id(paths[i].str());
			if (fid < frozen->file_langs.size()) frozen->file_langs[fid] = code::language_of(paths[i].str());
		}
		frozen->files.shrink_to_fit();

		frozen->names.reserve(std::max<size_t>(256, est_names / 2), std::max<size_t>(4096, est_names * 10));
		if (mtimes_out) mtimes_out->reserve(paths.size());

		// Locate each file_result by path_index so we emit symbols/includes strictly in file_id order (1..N).
		struct file_loc
		{
			uint32_t shard_idx = 0;
			uint32_t entry_idx = 0;
			bool present = false;
		};
		std::vector<file_loc> loc_by_path(paths.size());
		std::vector<std::vector<uint32_t>> shard_remaps(shards.size());

		for (size_t si = 0; si < shards.size(); ++si)
		{
			auto& shard = shards[si];
			auto& remap = shard_remaps[si];
			remap.resize(shard.names.size(), 0);
			for (uint32_t id = 1; id < static_cast<uint32_t>(shard.names.size()); ++id)
				remap[id] = frozen->names.id(shard.names.text(id));

			for (uint32_t ei = 0; ei < static_cast<uint32_t>(shard.files.size()); ++ei)
			{
				const size_t pi = shard.files[ei].path_index;
				if (pi < paths.size()) loc_by_path[pi] = {static_cast<uint32_t>(si), ei, true};
			}
		}
		frozen->names.shrink_to_fit();

		frozen->symbols.reserve(total_syms);
		frozen->includes.reserve(total_incs);
		frozen->file_offsets.resize(paths.size() + 2, 0);
		frozen->include_offsets.resize(paths.size() + 2, 0);

		std::vector<idx::reverse_index::file_tokens> rev_files;
		if (build_reverse_index) rev_files.reserve(paths.size());

		for (size_t pi = 0; pi < paths.size(); ++pi)
		{
			const uint32_t fid = static_cast<uint32_t>(pi + 1);
			frozen->file_offsets[fid] = static_cast<uint32_t>(frozen->symbols.size());
			frozen->include_offsets[fid] = static_cast<uint32_t>(frozen->includes.size());

			if (!loc_by_path[pi].present) continue;
			auto& fr = shards[loc_by_path[pi].shard_idx].files[loc_by_path[pi].entry_idx];
			const auto& remap = shard_remaps[loc_by_path[pi].shard_idx];

			if (mtimes_out) (*mtimes_out)[paths[pi]] = fr.modified;
			if (build_reverse_index && (!fr.idents.empty() || !fr.trigrams.empty()))
			{
				rev_files.push_back(
					{static_cast<uint32_t>(pi), std::move(fr.idents), std::move(fr.trigrams)});
			}

			for (auto& s : fr.symbols)
			{
				s.file = fid;
				s.name = remap[s.name];
				s.scope = remap[s.scope];
				frozen->symbols.push_back(s);
			}
			fr.symbols.clear();
			fr.symbols.shrink_to_fit();

			for (auto& inc : fr.includes)
			{
				inc.name = remap[inc.name];
				frozen->includes.push_back(inc);
			}
			fr.includes.clear();
			fr.includes.shrink_to_fit();
		}
		frozen->file_offsets[paths.size() + 1] = static_cast<uint32_t>(frozen->symbols.size());
		frozen->include_offsets[paths.size() + 1] = static_cast<uint32_t>(frozen->includes.size());

		// Drop shards early before reverse-index allocation to keep peak RAM minimal!
		shards.clear();
		shards.shrink_to_fit();
		shard_remaps.clear();
		loc_by_path.clear();

		// Build 4-byte CSR name_offsets + name_indices in two O(N) counting-sort passes (zero hash maps!).
		const size_t n_names = frozen->names.size();
		frozen->name_offsets.assign(n_names + 1, 0);
		for (const auto& s : frozen->symbols)
			if (s.name < n_names) ++frozen->name_offsets[s.name + 1];
		for (size_t i = 1; i <= n_names; ++i) frozen->name_offsets[i] += frozen->name_offsets[i - 1];

		frozen->name_indices.resize(frozen->symbols.size());
		std::vector<uint32_t> write_pos = frozen->name_offsets;
		for (uint32_t si = 0; si < static_cast<uint32_t>(frozen->symbols.size()); ++si)
		{
			const uint32_t nid = frozen->symbols[si].name;
			if (nid < n_names) frozen->name_indices[write_pos[nid]++] = si;
		}

		out.cpp->_count = frozen->symbols.size();
		out.cpp->_frozen = std::move(frozen);
		out.merge_ms = ms(clock::now() - t1);

		if (build_reverse_index)
		{
			const auto t2 = clock::now();
			std::vector<core::file_path> rev_paths(paths.begin(), paths.end());
			out.reverse = idx::reverse_index::build(std::move(rev_paths), std::move(rev_files));
			out.reverse_ms = ms(clock::now() - t2);
		}

		return out;
	}
}
