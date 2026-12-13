// cpp_resolve.cpp — Where a C or C++ name leads: a local from a scan of its function up to it, a member through the
// type of what it is reached through, worked out from the declarations along the way, and the rest through the
// namespaces the code is in and the files its #includes reach

#include "pch.h"
#include "cpp_resolve.h"

namespace cpp
{
	namespace
	{
		using tokens = std::vector<token>;
		constexpr auto npos = std::numeric_limits<size_t>::max();

		// The files a file's #includes reach, followed no further than this
		constexpr size_t max_visible_files = 6000;
		// A function this long has its locals looked for only near the name
		constexpr size_t max_local_scan_bytes = 1024 * 1024;

		bool is_one_of(const std::string_view word, const std::initializer_list<std::string_view> words)
		{
			return std::ranges::find(words, word) != words.end();
		}

		// What -> reaches through to its first template argument
		bool is_smart_pointer(const std::string_view name)
		{
			return is_one_of(name, {"unique_ptr", "shared_ptr", "weak_ptr", "observer_ptr", "intrusive_ptr", "ComPtr",
			                        "com_ptr", "scoped_refptr", "ref_ptr", "optional"});
		}

		// Containers whose elements are their first template argument; a map's [] gives its second
		bool is_sequence(const std::string_view name)
		{
			return is_one_of(name, {"vector", "array", "deque", "span", "list", "forward_list", "set", "unordered_set",
			                        "multiset", "small_vector", "initializer_list"});
		}

		bool is_map(const std::string_view name)
		{
			return is_one_of(name, {"map", "unordered_map", "multimap", "unordered_multimap", "flat_map"});
		}

		// The standard library's members: reached through something whose type is not known, a name like these is far
		// likelier to be one of them than a member of whichever class in the folder shares it
		bool is_standard_member(const std::string_view name)
		{
			return is_one_of(name, {"size",
			                        "empty",
			                        "begin",
			                        "end",
			                        "cbegin",
			                        "cend",
			                        "rbegin",
			                        "rend",
			                        "data",
			                        "c_str",
			                        "str",
			                        "get",
			                        "reset",
			                        "release",
			                        "swap",
			                        "push_back",
			                        "emplace_back",
			                        "pop_back",
			                        "push_front",
			                        "emplace_front",
			                        "pop_front",
			                        "front",
			                        "back",
			                        "insert",
			                        "emplace",
			                        "erase",
			                        "clear",
			                        "find",
			                        "count",
			                        "contains",
			                        "at",
			                        "resize",
			                        "reserve",
			                        "capacity",
			                        "substr",
			                        "append",
			                        "starts_with",
			                        "ends_with",
			                        "length",
			                        "first",
			                        "second",
			                        "lock",
			                        "use_count",
			                        "value",
			                        "has_value",
			                        "value_or",
			                        "load",
			                        "store",
			                        "exchange",
			                        "fetch_add",
			                        "fetch_sub",
			                        "join",
			                        "detach",
			                        "try_emplace",
			                        "insert_or_assign",
			                        "lower_bound",
			                        "upper_bound",
			                        "assign",
			                        "compare",
			                        "replace",
			                        "rfind",
			                        "find_first_of",
			                        "find_last_of",
			                        "find_first_not_of",
			                        "find_last_not_of",
			                        "shrink_to_fit",
			                        "remove_prefix",
			                        "remove_suffix",
			                        "what",
			                        "emplace_hint",
			                        "extract",
			                        "merge",
			                        "notify_one",
			                        "notify_all",
			                        "wait"});
		}

		bool is_builtin_type(const std::string_view word)
		{
			return is_one_of(word, {"auto", "int", "char", "bool", "float", "double", "void", "long", "short", "signed",
			                        "unsigned", "wchar_t", "char8_t", "char16_t", "char32_t"});
		}

		// What may come before a declaration's type
		bool is_decl_specifier(const std::string_view word)
		{
			return is_one_of(word, {"const", "static", "constexpr", "inline", "volatile", "mutable", "thread_local",
			                        "register", "extern", "constinit", "typename", "struct", "class", "enum", "union",
			                        "unsigned", "signed", "long", "short"});
		}

		bool is_class_kind(const symbol_kind kind)
		{
			return kind == symbol_kind::class_type || kind == symbol_kind::struct_type ||
			       kind == symbol_kind::union_type;
		}

		bool is_name_byte(const char c)
		{
			const auto u = static_cast<unsigned char>(c);
			return (u >= 'a' && u <= 'z') || (u >= 'A' && u <= 'Z') || (u >= '0' && u <= '9') || u == '_' || u >= 0x80;
		}

		bool is_name(const token& t)
		{
			return t.type == token_type::identifier;
		}

		bool is_punct(const token& t, const std::string_view p)
		{
			return t.is_punct(p);
		}

		bool is_declarator_part(const token& t)
		{
			return is_punct(t, "*") || is_punct(t, "&") || is_punct(t, "&&") || t.kw == keyword::const_ ||
			       t.text == "volatile";
		}

		// The last part of a qualified name, and what qualifies it
		std::string_view last_part(const std::string_view qualified)
		{
			const auto sep = qualified.rfind("::");
			return sep == std::string_view::npos ? qualified : qualified.substr(sep + 2);
		}

		std::string_view qualifier_part(const std::string_view qualified)
		{
			const auto sep = qualified.rfind("::");
			return sep == std::string_view::npos ? std::string_view{} : qualified.substr(0, sep);
		}

		// Whether code in scope is inside outer: the global scope holds everything, a::b holds a::b::c but not a::bc
		bool is_within(const std::string_view scope, const std::string_view outer)
		{
			return outer.empty() || scope == outer ||
			       (scope.size() > outer.size() + 1 && scope.starts_with(outer) && scope[outer.size()] == ':');
		}

		// The bracket matching t[at], forward from an opening one or back from a closing one; npos for none
		size_t matching(const tokens& t, const size_t at, const size_t limit)
		{
			const auto open = t[at].text;
			const auto pair = open == "(" ? ")" : open == "[" ? "]" : open == "{" ? "}" : open == "<" ? ">" : "";
			if (!pair[0]) return npos;
			int depth = 0;
			for (auto i = at; i < limit; ++i)
			{
				if (t[i].type != token_type::punct) continue;
				if (t[i].text == open) ++depth;
				else if (t[i].text == pair && --depth == 0) return i;
			}
			return npos;
		}

		size_t matching_back(const tokens& t, const size_t at)
		{
			const auto close = t[at].text;
			const auto pair = close == ")" ? "(" : close == "]" ? "[" : close == "}" ? "{" : close == ">" ? "<" : "";
			if (!pair[0]) return npos;
			int depth = 0;
			for (auto i = at + 1; i-- > 0;)
			{
				if (t[i].type != token_type::punct) continue;
				if (t[i].text == close) ++depth;
				else if (t[i].text == pair && --depth == 0) return i;
			}
			return npos;
		}

		size_t token_at(const tokens& t, const uint32_t line, const uint32_t column)
		{
			for (size_t i = 0; i < t.size(); ++i)
				if (t[i].line == line && t[i].column == column && is_name(t[i])) return i;
			return npos;
		}

		// How many arguments the call whose ( is at t[open] passes, or -1 where it cannot be told
		int argument_count(const tokens& t, const size_t open)
		{
			const auto close = matching(t, open, t.size());
			if (close == npos) return -1;
			if (close == open + 1) return 0;
			auto count = 1;
			auto nest = 0;
			for (auto k = open + 1; k < close; ++k)
			{
				if (is_punct(t[k], "(") || is_punct(t[k], "[") || is_punct(t[k], "{")) ++nest;
				else if (is_punct(t[k], ")") || is_punct(t[k], "]") || is_punct(t[k], "}")) --nest;
				else if (is_punct(t[k], ",") && nest == 0) ++count;
			}
			return count;
		}

		// A type as it is written: a qualified name, its template's arguments, whether it is a raw pointer, and where it
		// was written - the scope and the file its names are looked up from
		struct type_ref
		{
			std::string name{};
			std::string qualifier{};
			std::vector<type_ref> args{};
			bool pointer = false;
			std::string scope{};
			uint32_t file = 0;
		};

		// Says where a type and its arguments were written
		void written_in(type_ref& type, const std::string_view scope, const uint32_t file)
		{
			type.scope = std::string(scope);
			type.file = file;
			for (auto& arg : type.args) written_in(arg, scope, file);
		}

		// The type written forward from t[i] up to end - cv and elaborations, a qualified name with its template's
		// arguments, then * and & - leaving i after it
		type_ref parse_type(const tokens& t, size_t& i, size_t end, int depth = 0);

		// A template's arguments, from the < at t[open] to its matching >, each a type
		std::vector<type_ref> parse_arguments(const tokens& t, const size_t open, const size_t close, const int depth)
		{
			std::vector<type_ref> out;
			for (auto i = open + 1; i < close;)
			{
				const auto from = i;
				out.push_back(parse_type(t, i, close, depth + 1));
				// What the type leaves - a number, an expression - up to the comma at its own depth
				for (auto nest = 0; i < close; ++i)
				{
					if (is_punct(t[i], "(") || is_punct(t[i], "<") || is_punct(t[i], "[")) ++nest;
					else if (is_punct(t[i], ")") || is_punct(t[i], ">") || is_punct(t[i], "]")) --nest;
					else if (is_punct(t[i], ",") && nest == 0) break;
				}
				if (i < close && is_punct(t[i], ",")) ++i;
				if (i == from) ++i;
			}
			return out;
		}

		type_ref parse_type(const tokens& t, size_t& i, const size_t end, const int depth)
		{
			type_ref out;
			while (i < end && is_name(t[i]) && is_decl_specifier(t[i].text) && !is_builtin_type(t[i].text)) ++i;
			if (i < end && is_punct(t[i], "::")) ++i;
			while (i < end && is_name(t[i]))
			{
				if (!out.name.empty())
				{
					if (!out.qualifier.empty()) out.qualifier += "::";
					out.qualifier += out.name;
				}
				out.name = std::string(t[i].text);
				out.args.clear();
				++i;
				if (i < end && is_punct(t[i], "<") && depth < 6)
				{
					const auto close = matching(t, i, end);
					if (close == npos) break;
					out.args = parse_arguments(t, i, close, depth);
					i = close + 1;
				}
				if (i + 1 < end && is_punct(t[i], "::") && is_name(t[i + 1]))
				{
					++i;
					continue;
				}
				break;
			}
			while (i < end && is_declarator_part(t[i]))
			{
				if (is_punct(t[i], "*")) out.pointer = true;
				++i;
			}
			return out;
		}

		// The names of a template's parameters, between the < at t[open] and the > at t[close]: template <class T,
		// int N = 3> names T and N
		std::vector<std::string> template_parameters(const tokens& t, const size_t open, const size_t close)
		{
			std::vector<std::string> out;
			for (auto k = open + 1; k < close; ++k)
			{
				const auto ends = k + 1 == close || is_punct(t[k + 1], ",") || is_punct(t[k + 1], "=");
				if (is_name(t[k]) && t[k].kw == keyword::none && ends) out.emplace_back(t[k].text);
				// A default is passed over to the next comma at the list's own depth
				if (k + 1 < close && is_punct(t[k + 1], "="))
					for (auto nest = 0; k + 1 < close; ++k)
					{
						if (is_punct(t[k + 1], "<") || is_punct(t[k + 1], "(")) ++nest;
						else if (is_punct(t[k + 1], ">") || is_punct(t[k + 1], ")")) --nest;
						else if (nest == 0 && is_punct(t[k + 1], ",")) break;
					}
			}
			return out;
		}

		// Where a type's template parameters stand, what it was made with for them: as<change_row>() of a
		// template <typename T> std::shared_ptr<T> as() gives std::shared_ptr<change_row>
		void substitute(type_ref& type, const std::vector<std::string>& parameters, const std::vector<type_ref>& given)
		{
			if (type.qualifier.empty() && type.args.empty())
			{
				const auto k = static_cast<size_t>(std::ranges::find(parameters, type.name) - parameters.begin());
				if (k < parameters.size() && k < given.size())
				{
					const auto pointer = type.pointer;
					type = given[k];
					type.pointer = type.pointer || pointer;
					return;
				}
			}
			for (auto& arg : type.args) substitute(arg, parameters, given);
		}

		// Whether what lies between t[open] and t[close] reads as a template's arguments rather than a comparison: no
		// operator a type never holds, outside the parentheses of a function type
		bool looks_like_template_arguments(const tokens& t, const size_t open, const size_t close)
		{
			size_t nest = 0;
			for (auto k = open + 1; k < close; ++k)
			{
				if (is_punct(t[k], "(")) ++nest;
				else if (is_punct(t[k], ")") && nest > 0) --nest;
				else if (nest == 0 && t[k].type == token_type::punct &&
				         is_one_of(t[k].text,
				                   {"&&", "||", "==", "!=", "<=", ">=", "?", "+", "-", "/", "%", "!", ".", "->", "="}))
					return false;
			}
			return true;
		}

		// Where the type of the name at t[d] starts: back over the declarator's * & and const to the type's name, its
		// template's arguments and its qualifier; npos where nothing before it is a type
		size_t type_start(const tokens& t, const size_t d)
		{
			if (d == 0 || d == npos) return npos;
			auto j = d - 1;
			while (j > 0 && is_declarator_part(t[j])) --j;
			if (is_punct(t[j], ">"))
			{
				const auto open = matching_back(t, j);
				if (open == npos || open == 0 || !looks_like_template_arguments(t, open, j)) return npos;
				j = open - 1;
			}
			if (!is_name(t[j]) || (t[j].kw != keyword::none && !is_builtin_type(t[j].text))) return npos;
			while (j >= 2 && is_punct(t[j - 1], "::") && is_name(t[j - 2])) j -= 2;
			if (j >= 1 && is_punct(t[j - 1], "::")) --j;
			return j;
		}

		// Whether a parenthesis opens what declares names: parameters - the function's, a lambda's, a catch's - or the
		// condition of a for, an if, a while or a switch, whose declarations are given what they hold
		enum class paren_kind : uint8_t
		{
			none,
			parameters,
			condition,
			other,
		};

		// Whether the name at t[i] is declared there: a local, a parameter, a structured binding, a type declared in
		// the function. after_comma says the statement it is in declares already, so a name after its comma is another
		bool declares(const tokens& t, const size_t i, const paren_kind inside, const bool after_comma)
		{
			if (t[i].type != token_type::identifier || t[i].kw != keyword::none || i == 0 || i + 1 >= t.size())
				return false;
			const auto& next = t[i + 1];
			if (next.type != token_type::punct) return false;
			const auto& prev = t[i - 1];
			// auto [a, b] = ..., and const auto& [k, v] : ...
			if ((is_punct(prev, "[") || is_punct(prev, ",")) && (is_punct(next, ",") || is_punct(next, "]")))
			{
				for (auto k = i - 1; k > 0; --k)
				{
					if (is_punct(t[k], "["))
						return t[k - 1].kw == keyword::auto_ || is_punct(t[k - 1], "&") || is_punct(t[k - 1], "&&");
					if (t[k].type != token_type::identifier && !is_punct(t[k], ",")) break;
				}
			}
			// What may follow a declared name where it is
			const auto follows = inside == paren_kind::parameters ? is_one_of(next.text, {",", ")", "=", "["})
			                     : inside == paren_kind::condition
			                         ? is_one_of(next.text, {"=", "{", ":", ";"})
			                         : is_one_of(next.text, {"=", ";", ",", "{", "(", "["});
			if (!follows) return false;
			if (prev.kw == keyword::using_ || prev.kw == keyword::struct_ || prev.kw == keyword::class_ ||
			    prev.kw == keyword::enum_ || prev.kw == keyword::union_)
				return inside == paren_kind::none;
			if (is_punct(prev, "[")) return false;
			// int a = 1, b: a declarator after the first
			if (is_punct(prev, ",")) return after_comma && inside == paren_kind::none;
			const auto start = type_start(t, i);
			if (start == npos) return false;
			// a && b(c) is a condition, not b declared as a T&&, which outside parameters only auto&& is
			if (inside != paren_kind::parameters && t[start].kw != keyword::auto_)
				for (auto k = start + 1; k < i; ++k)
					if (is_punct(t[k], "&&")) return false;
			auto k = start;
			while (k > 0 && is_name(t[k - 1]) && is_decl_specifier(t[k - 1].text)) --k;
			if (k == 0) return inside == paren_kind::none;
			const auto& before = t[k - 1];
			if (is_punct(before, "(") || is_punct(before, ","))
				return inside == paren_kind::parameters || inside == paren_kind::condition;
			if (is_punct(before, ";")) return inside == paren_kind::none || inside == paren_kind::condition;
			if (is_punct(before, "{") || is_punct(before, "}") || is_punct(before, ":"))
				return inside == paren_kind::none;
			return false;
		}

		struct local_decl
		{
			size_t token = npos;
			int depth = 0;
		};

		struct local_scan
		{
			size_t found = npos;
			bool at_site = false;
		};

		// The declaration of name in scope at t[site], scanning the function from just after its name: blocks hide
		// what they declare once they close, and what a for, an if, a while, a catch or a lambda declares in its
		// parentheses belongs to the block after them
		local_scan scan_locals(const tokens& t, const size_t begin, const size_t site, const std::string_view name)
		{
			local_scan out;
			std::vector<local_decl> visible;
			std::vector<local_decl> pending;
			auto pending_ready = false;
			// A block's own parentheses, and whether its statement declares
			struct frame
			{
				std::vector<paren_kind> parens;
				bool declaring = false;
			};
			std::vector<frame> frames(1);
			auto depth = 0;
			auto in_signature = true;
			auto parameters_done = false;

			for (auto i = begin; i <= site && i < t.size(); ++i)
			{
				const auto& tok = t[i];
				if (tok.in_directive) continue;
				auto& f = frames.back();
				if (tok.type == token_type::punct)
				{
					if (tok.text == "(")
					{
						auto kind = paren_kind::other;
						if (in_signature && !parameters_done && frames.size() == 1 && f.parens.empty())
							kind = paren_kind::parameters;
						else if (i > 0 && (is_punct(t[i - 1], "]") || t[i - 1].text == "catch"))
							kind = paren_kind::parameters;
						else if (i > 0 && is_one_of(t[i - 1].text, {"for", "if", "while", "switch"}))
							kind = paren_kind::condition;
						f.parens.push_back(kind);
					}
					else if (tok.text == ")")
					{
						if (f.parens.empty()) continue;
						const auto kind = f.parens.back();
						f.parens.pop_back();
						if (in_signature && !parameters_done && frames.size() == 1 && f.parens.empty())
							parameters_done = true;
						else if (kind != paren_kind::other && !pending.empty()) pending_ready = true;
					}
					else if (tok.text == "{")
					{
						++depth;
						if (frames.size() == 1 && f.parens.empty()) in_signature = false;
						f.declaring = false;
						frames.emplace_back();
						if (pending_ready)
						{
							for (auto& d : pending)
							{
								d.depth = depth;
								visible.push_back(d);
							}
							pending.clear();
							pending_ready = false;
						}
					}
					else if (tok.text == "}")
					{
						std::erase_if(visible, [depth](const local_decl& d) { return d.depth == depth; });
						if (frames.size() > 1) frames.pop_back();
						if (depth > 0) --depth;
						frames.back().declaring = false;
						if (pending_ready)
						{
							pending.clear();
							pending_ready = false;
						}
					}
					else if (tok.text == ";" && f.parens.empty())
					{
						f.declaring = false;
						if (pending_ready)
						{
							pending.clear();
							pending_ready = false;
						}
					}
					continue;
				}
				if (tok.type != token_type::identifier || tok.kw != keyword::none) continue;

				const auto inside = f.parens.empty() ? paren_kind::none : f.parens.back();
				const auto after_comma = f.declaring && f.parens.empty() && is_punct(t[i - 1], ",");
				if (!declares(t, i, inside, after_comma)) continue;
				if (f.parens.empty()) f.declaring = true;
				if (tok.text != name) continue;
				if (i == site)
				{
					out.found = i;
					out.at_site = true;
					return out;
				}
				// The function's own parameters are seen everywhere in it
				if (in_signature && !parameters_done && frames.size() == 1 && f.parens.size() == 1)
					visible.push_back({i, 0});
				else if (!f.parens.empty()) pending.push_back({i, depth});
				else visible.push_back({i, depth});
			}

			for (const auto& d : visible)
				if (out.found == npos || d.token > out.found) out.found = d.token;
			for (const auto& d : pending)
				if (out.found == npos || d.token > out.found) out.found = d.token;
			return out;
		}

		// Where the postfix expression ending at t[last] starts: names joined by . -> and ::, calls with their template
		// arguments, and subscripts; npos where it is not one
		size_t chain_start(const tokens& t, const size_t last)
		{
			if (last == npos || last >= t.size()) return npos;
			auto j = last;
			for (;;)
			{
				if (is_punct(t[j], ")") || is_punct(t[j], "]"))
				{
					const auto open = matching_back(t, j);
					if (open == npos || open == 0) return npos;
					j = open - 1;
					if (is_punct(t[j], ">"))
					{
						const auto angle = matching_back(t, j);
						if (angle == npos || angle == 0) return npos;
						j = angle - 1;
					}
					if (!is_name(t[j]) && !is_punct(t[j], ")") && !is_punct(t[j], "]")) return open;
					continue;
				}
				if (!is_name(t[j])) return npos;
				if (j >= 2 && (is_punct(t[j - 1], ".") || is_punct(t[j - 1], "->") || is_punct(t[j - 1], "::")))
				{
					if (is_punct(t[j - 1], "::") && !is_name(t[j - 2]) && !is_punct(t[j - 2], ">")) return j - 1;
					j -= 2;
					continue;
				}
				return j;
			}
		}

		struct context
		{
			uint32_t file = 0;
			// The scope the code is in, innermost: cpp::index in a method of cpp::index
			std::string scope;
			// The class whose method it is in, if any
			std::string cls;
			// The tokens of the function it is in, from just after its name, for its locals
			const tokens* toks = nullptr;
			size_t begin = npos;
		};
	}

	struct resolver::impl
	{
		const index& idx;
		text_reader read;
		// Where a guess may be found, in lower case with /: the folder the name's file is worked on in
		std::string home;

		// Each file's line starts, as it was read
		std::unordered_map<uint32_t, std::vector<size_t>> starts;
		// File name in lower case -> the files of that name, for #includes not found beside the file naming them
		std::unordered_map<std::string, std::vector<uint32_t>> by_name;
		bool by_name_built = false;
		std::unordered_map<uint32_t, std::unordered_set<uint32_t>> visible;

		impl(const index& i, text_reader r) : idx(i), read(std::move(r)) {}

		const std::vector<size_t>& line_starts(const uint32_t file, const std::string_view text)
		{
			auto& found = starts[file];
			if (found.empty())
			{
				found.push_back(0);
				for (size_t i = 0; i < text.size(); ++i)
					if (text[i] == '\n') found.push_back(i + 1);
			}
			return found;
		}

		// The code from the start of a line to an offset, as tokens whose lines are the file's; comments left out
		static tokens scan(const std::string_view text, const std::vector<size_t>& line_start, const uint32_t first,
		                   const size_t end)
		{
			tokens out;
			if (first >= line_start.size()) return out;
			const auto begin = line_start[first];
			lexer lex(text.substr(begin, std::min(end, text.size()) - begin));
			for (auto tok = lex.next(); tok.type != token_type::end; tok = lex.next())
			{
				if (tok.type == token_type::comment) continue;
				tok.line += first;
				out.push_back(tok);
			}
			return out;
		}

		//
		// The files a file sees through its #includes
		//

		static std::string normal(std::string_view path)
		{
			std::string out;
			out.reserve(path.size());
			for (const auto c : path)
				out += c == '\\' ? '/' : static_cast<char>(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c);
			return out;
		}

		void build_by_name()
		{
			if (std::exchange(by_name_built, true)) return;
			const auto add = [this](const uint32_t file)
			{
				const auto path = idx.file_path(file);
				const auto name = normal(path.substr(path.find_last_of("\\/") + 1));
				auto& files = by_name[name];
				if (std::ranges::find(files, file) == files.end()) files.push_back(file);
			};
			idx.for_each_file([&](const uint32_t file, std::span<const symbol>) { add(file); });
			idx.for_each_includes([&](const uint32_t file, std::span<const include_entry>) { add(file); });
		}

		// The file an #include names: beside the file naming it, with .. and . taken out, else the indexed file whose
		// path ends with it, the one sharing most of its path with the file naming it
		uint32_t resolve_include(const uint32_t from, const std::string_view name)
		{
			const auto from_path = idx.file_path(from);
			if (const auto sep = from_path.find_last_of("\\/"); sep != std::string_view::npos)
			{
				const auto separator = from_path[sep];
				std::vector<std::string_view> parts;
				const auto split = [&parts](const std::string_view text)
				{
					for (size_t start = 0; start <= text.size();)
					{
						auto end = text.find_first_of("\\/", start);
						if (end == std::string_view::npos) end = text.size();
						const auto part = text.substr(start, end - start);
						if (part == "..")
						{
							if (!parts.empty()) parts.pop_back();
						}
						else if (!part.empty() && part != ".") parts.push_back(part);
						start = end + 1;
					}
				};
				split(from_path.substr(0, sep));
				split(name);
				std::string joined = from_path.starts_with('/') ? "/" : "";
				for (const auto& part : parts)
				{
					if (!joined.empty() && joined.back() != '/') joined += separator;
					joined += part;
				}
				if (const auto found = idx.find_file(joined); found != 0) return found;
			}

			build_by_name();
			const auto wanted = normal(name);
			const auto files = by_name.find(wanted.substr(wanted.find_last_of('/') + 1));
			if (files == by_name.end()) return 0;
			const auto from_normal = normal(from_path);
			uint32_t best = 0;
			size_t best_shared = 0;
			for (const auto file : files->second)
			{
				const auto path = normal(idx.file_path(file));
				if (path != wanted && !(path.ends_with(wanted) && path[path.size() - wanted.size() - 1] == '/'))
					continue;
				const auto shared = static_cast<size_t>(std::ranges::mismatch(path, from_normal).in1 - path.begin());
				if (best == 0 || shared > best_shared)
				{
					best = file;
					best_shared = shared;
				}
			}
			return best;
		}

		const std::unordered_set<uint32_t>& visible_from(const uint32_t file)
		{
			if (const auto found = visible.find(file); found != visible.end()) return found->second;
			auto& seen = visible[file];
			std::vector<uint32_t> queue{file};
			seen.insert(file);
			for (size_t q = 0; q < queue.size() && seen.size() < max_visible_files; ++q)
			{
				for (const auto& inc : idx.includes_in_file(queue[q]))
				{
					const auto to = resolve_include(queue[q], idx.include_name(inc));
					if (to != 0 && seen.insert(to).second) queue.push_back(to);
				}
			}
			return seen;
		}

		bool sees(const uint32_t file, const uint32_t other)
		{
			return file == other || visible_from(file).contains(other);
		}

		// Whether a guess may be in a file: one in the folder the name's file is worked on in
		bool near(const uint32_t file) const { return home.empty() || normal(idx.file_path(file)).starts_with(home); }

		//
		// Classes, their members and bases, and what a type's name means
		//

		// Every symbol of a scope's name in the given scope
		std::vector<symbol> in_scope(const std::string_view scope, const std::string_view name) const
		{
			std::vector<symbol> out;
			for (const auto& s : idx.find(name))
				if (idx.scope_of(s) == scope) out.push_back(s);
			return out;
		}

		// The members of a class by a name, its bases searched where it declares none: a base named after one of the
		// template's parameters is what the class was made with for it, as control_with_features<doc_view, view_base>
		// derives from view_base
		std::vector<symbol> members_of(const std::string& cls, const std::string_view name, const int depth = 0,
		                               const std::vector<type_ref>& arguments = {})
		{
			auto out = in_scope(cls, name);
			if (!out.empty() || depth >= 6) return out;
			const auto shape = shape_of(cls);
			for (auto base : shape.bases)
			{
				if (base.qualifier.empty())
				{
					const auto k = static_cast<size_t>(std::ranges::find(shape.parameters, base.name) -
					                                   shape.parameters.begin());
					if (k < shape.parameters.size())
					{
						if (k >= arguments.size()) continue;
						base = arguments[k];
					}
				}
				const auto qualified = class_named(base, 0, {});
				if (!qualified || *qualified == cls) continue;
				out = members_of(*qualified, name, depth + 1, base.args);
				if (!out.empty()) return out;
			}
			return out;
		}

		// The class a type names - through its aliases - as a qualified name: looked up from where the type was written,
		// the one that file sees - or, where it only names a class it declared ahead, the one the name's own file sees -
		// and the scope holds first, then the one sharing most of its path
		std::optional<std::string> class_named(const type_ref& type, const uint32_t site_file, std::string_view scope)
		{
			const auto file = type.file != 0 ? type.file : site_file;
			if (type.file != 0) scope = type.scope;
			const auto here = normal(idx.file_path(file));
			std::optional<std::string> best;
			auto best_score = -1;
			for (const auto& s : idx.find(type.name))
			{
				if (!is_class_kind(s.kind)) continue;
				const auto s_scope = idx.scope_of(s);
				if (!type.qualifier.empty() && !scope_matches(s_scope, type.qualifier)) continue;
				auto score = (s.flags & symbol_flag::definition) != 0 ? 10 : 0;
				if (sees(file, s.file)) score += 40;
				else if (site_file != 0 && sees(site_file, s.file)) score += 30;
				if (is_within(scope, s_scope)) score += s_scope.empty() ? 10 : 20;
				const auto path = normal(idx.file_path(s.file));
				score += static_cast<int>(
					std::min<ptrdiff_t>(9, std::count(path.begin(), std::ranges::mismatch(path, here).in1, '/')));
				if (score > best_score)
				{
					best_score = score;
					best = idx.qualified_name(s);
				}
			}
			return best;
		}

		// A type with the aliases it is written through taken away: doc_view_ptr is std::unique_ptr<doc_view>
		type_ref unalias(type_ref type, const uint32_t site_file, const std::string_view site_scope, const int depth)
		{
			for (auto step = 0; step < 4 && depth < 8; ++step)
			{
				const auto file = type.file != 0 ? type.file : site_file;
				const auto scope = type.file != 0 ? std::string(type.scope) : std::string(site_scope);
				const symbol* alias = nullptr;
				auto best_score = -1;
				const auto found = idx.find(type.name);
				for (const auto& s : found)
				{
					// Only an alias where the type was written, or where the name is, sees it: another file's of the
					// same name is not this
					if (s.kind != symbol_kind::type_alias || (!sees(file, s.file) && !sees(site_file, s.file)))
						continue;
					const auto s_scope = idx.scope_of(s);
					if (!type.qualifier.empty() && !scope_matches(s_scope, type.qualifier)) continue;
					const auto score = is_within(scope, s_scope) ? 2 : 0;
					if (score > best_score)
					{
						best_score = score;
						alias = &s;
					}
				}
				if (!alias) return type;
				auto target = declared_type(*alias, depth + 1);
				if (!target || (target->name == type.name && target->qualifier == type.qualifier)) return type;
				target->pointer = target->pointer || type.pointer;
				type = std::move(*target);
			}
			return type;
		}

		// The class a member is looked for in, reaching through what is written: a pointer or a smart pointer by ->,
		// a class by .; none for the standard library's or what is not known
		std::optional<std::string> class_for_access(const type_ref& written, const bool arrow, const uint32_t file,
		                                            const std::string_view scope, const int depth = 0)
		{
			if (depth > 4) return std::nullopt;
			auto type = unalias(written, file, scope, depth);
			if (arrow)
			{
				if (type.pointer)
				{
					type.pointer = false;
					return class_named(type, file, scope);
				}
				if (is_smart_pointer(type.name) && !type.args.empty())
					return class_for_access(type.args.front(), false, file, scope, depth + 1);
				return std::nullopt;
			}
			if (type.pointer || is_smart_pointer(type.name)) return std::nullopt;
			return class_named(type, file, scope);
		}

		// What a class is made of, read from where it is defined: its template's parameters, and its bases as written
		struct class_shape
		{
			std::vector<std::string> parameters;
			std::vector<type_ref> bases;
		};
		std::unordered_map<std::string, class_shape> shapes;

		class_shape shape_of(const std::string& cls)
		{
			if (const auto found = shapes.find(cls); found != shapes.end()) return found->second;
			class_shape out;
			for (const auto& s : idx.find(last_part(cls)))
			{
				if (!is_class_kind(s.kind) || (s.flags & symbol_flag::definition) == 0 || idx.qualified_name(s) != cls)
					continue;
				const auto text = read(s.file);
				if (text.empty()) continue;
				const auto& lines = line_starts(s.file, text);
				const auto first = s.line >= 4 ? s.line - 4 : 0u;
				const auto end_line = std::min<size_t>(s.line + 8, lines.size());
				const auto t = scan(text, lines, first, end_line < lines.size() ? lines[end_line] : text.size());
				auto i = token_at(t, s.line, s.column);
				if (i == npos) continue;

				// template <class Derived, class Base = control> before class or struct: each parameter's name
				if (i >= 2 && (t[i - 1].kw == keyword::class_ || t[i - 1].kw == keyword::struct_) &&
				    is_punct(t[i - 2], ">"))
				{
					if (const auto open = matching_back(t, i - 2);
					    open != npos && open > 0 && t[open - 1].kw == keyword::template_)
						out.parameters = template_parameters(t, open, i - 2);
				}

				for (++i; i < t.size() && !is_punct(t[i], ":") && !is_punct(t[i], "{") && !is_punct(t[i], ";"); ++i)
				{
				}
				if (i < t.size() && is_punct(t[i], ":"))
				{
					const auto own_scope = idx.scope_of(s);
					for (++i; i < t.size() && !is_punct(t[i], "{");)
					{
						while (i < t.size() && is_one_of(t[i].text, {"public", "protected", "private", "virtual"})) ++i;
						auto base = parse_type(t, i, t.size());
						if (!base.name.empty())
						{
							written_in(base, own_scope, s.file);
							out.bases.push_back(std::move(base));
						}
						while (i < t.size() && !is_punct(t[i], ",") && !is_punct(t[i], "{")) ++i;
						if (i < t.size() && is_punct(t[i], ",")) ++i;
					}
				}
				break;
			}
			return shapes[cls] = std::move(out);
		}

		// The type a symbol is declared with: a variable's or a member's, what a function returns, what an alias names;
		// and, where asked, the parameters of the template a function is
		std::optional<type_ref> declared_type(const symbol& s, const int depth,
		                                      std::vector<std::string>* parameters = nullptr)
		{
			if (depth > 8) return std::nullopt;
			const auto text = read(s.file);
			if (text.empty()) return std::nullopt;
			const auto& lines = line_starts(s.file, text);
			if (s.line >= lines.size()) return std::nullopt;
			const auto first = s.line >= 3 ? s.line - 3 : 0u;
			const auto end_line = std::min<size_t>(s.line + 6, lines.size());
			const auto t = scan(text, lines, first, end_line < lines.size() ? lines[end_line] : text.size());
			const auto d = token_at(t, s.line, s.column);
			if (d == npos) return std::nullopt;
			// Its names are looked up from where it is declared
			const auto declared = [&](type_ref type) -> std::optional<type_ref>
			{
				if (type.name.empty() || type.name == "auto") return std::nullopt;
				written_in(type, idx.scope_of(s), s.file);
				return type;
			};

			if (s.kind == symbol_kind::type_alias)
			{
				if (d + 1 < t.size() && is_punct(t[d + 1], "="))
				{
					auto i = d + 2;
					return declared(parse_type(t, i, t.size()));
				}
				for (auto k = d; k-- > 0;)
				{
					if (t[k].kw == keyword::typedef_)
					{
						auto i = k + 1;
						return declared(parse_type(t, i, d));
					}
					if (is_punct(t[k], ";") || is_punct(t[k], "{") || is_punct(t[k], "}")) break;
				}
				return std::nullopt;
			}

			auto q = d;
			while (q >= 2 && is_punct(t[q - 1], "::") && is_name(t[q - 2])) q -= 2;
			const auto start = type_start(t, q);
			if (start == npos) return std::nullopt;
			if (parameters)
			{
				// Back over specifiers and attributes to a template's parameters
				auto k = start;
				while (k > 0)
				{
					const auto& p = t[k - 1];
					if (is_name(p) && (is_decl_specifier(p.text) ||
					                   is_one_of(p.text, {"virtual", "explicit", "friend", "nodiscard", "noexcept"})))
						--k;
					else if (is_punct(p, "]"))
					{
						const auto open = matching_back(t, k - 1);
						if (open == npos) break;
						k = open;
					}
					else break;
				}
				if (k > 1 && is_punct(t[k - 1], ">"))
					if (const auto open = matching_back(t, k - 1);
					    open != npos && open > 0 && t[open - 1].kw == keyword::template_)
						*parameters = template_parameters(t, open, k - 1);
			}
			auto i = start;
			auto type = parse_type(t, i, q);
			if (type.name == "auto" && s.kind == symbol_kind::function && d + 1 < t.size() && is_punct(t[d + 1], "("))
			{
				// auto f(...) -> type
				auto close = matching(t, d + 1, t.size());
				if (close == npos) return std::nullopt;
				for (i = close + 1;
				     i < t.size() && !is_punct(t[i], "->") && !is_punct(t[i], "{") && !is_punct(t[i], ";"); ++i)
				{
				}
				if (i < t.size() && is_punct(t[i], "->"))
				{
					++i;
					return declared(parse_type(t, i, t.size()));
				}
			}
			return declared(std::move(type));
		}

		//
		// What a name means
		//

		// How many parameters a function takes: the fewest it must be given and the most it may, or -1 for unknown
		std::pair<int, int> parameter_range(const symbol& s)
		{
			const auto text = read(s.file);
			if (text.empty()) return {-1, -1};
			const auto& lines = line_starts(s.file, text);
			if (s.line >= lines.size()) return {-1, -1};
			const auto end_line = std::min<size_t>(s.line + 12, lines.size());
			const auto t = scan(text, lines, s.line, end_line < lines.size() ? lines[end_line] : text.size());
			const auto d = token_at(t, s.line, s.column);
			if (d == npos || d + 1 >= t.size() || !is_punct(t[d + 1], "(")) return {-1, -1};
			const auto close = matching(t, d + 1, t.size());
			if (close == npos) return {-1, -1};
			if (close == d + 2 || (close == d + 3 && t[d + 2].text == "void")) return {0, 0};
			auto count = 1;
			auto defaults = 0;
			auto defaulted = false;
			auto variadic = false;
			auto nest = 0;
			for (auto k = d + 2; k < close; ++k)
			{
				if (is_punct(t[k], "(") || is_punct(t[k], "[") || is_punct(t[k], "{") || is_punct(t[k], "<")) ++nest;
				else if (is_punct(t[k], ")") || is_punct(t[k], "]") || is_punct(t[k], "}") || is_punct(t[k], ">"))
					--nest;
				else if (nest == 0 && is_punct(t[k], ","))
				{
					++count;
					defaulted = false;
				}
				else if (nest == 0 && is_punct(t[k], "=") && !std::exchange(defaulted, true)) ++defaults;
				else if (is_punct(t[k], "...")) variadic = true;
			}
			return {count - defaults, variadic ? std::numeric_limits<int>::max() : count};
		}

		// Whether symbols are in more than one scope: a guess among them is one of several things
		bool spans_scopes(const std::vector<symbol>& found) const
		{
			return std::ranges::any_of(found,
			                           [&](const symbol& s) { return idx.scope_of(s) != idx.scope_of(found.front()); });
		}

		// The likeliest first: an overload taking as many arguments as are given, a definition over a declaration -
		// or, at a declaration, its other half - then what is in the file, then what shares most of its path, a
		// definition for another system last
		void rank(std::vector<symbol>& found, const uint32_t file, const int arguments, const bool prefer_definition)
		{
			if (found.size() < 2) return;
			const auto here = normal(idx.file_path(file));
			struct scored
			{
				symbol s;
				int score = 0;
			};
			std::vector<scored> order;
			order.reserve(found.size());
			for (const auto& s : found)
			{
				auto score = 0;
				if (arguments >= 0 && s.kind == symbol_kind::function)
				{
					const auto [least, most] = parameter_range(s);
					if (least >= 0 && arguments >= least && arguments <= most) score += 1000;
				}
				if (((s.flags & symbol_flag::definition) != 0) == prefer_definition) score += 100;
				if (s.file == file) score += 20;
				if ((s.flags & symbol_flag::alternative_branch) != 0) score -= 10;
				const auto path = normal(idx.file_path(s.file));
				score += static_cast<int>(
					std::min<ptrdiff_t>(9, std::count(path.begin(), std::ranges::mismatch(path, here).in1, '/')));
				if (for_another_system(path)) score -= 30;
				order.push_back({s, score});
			}
			std::ranges::stable_sort(order, [](const scored& a, const scored& b) { return a.score > b.score; });
			for (size_t k = 0; k < order.size(); ++k) found[k] = order[k].s;
		}

		// A source in a folder for a system other than this one's: posix/ on Windows, win/ elsewhere
		static bool for_another_system(const std::string_view path)
		{
			const auto in = [path](const std::initializer_list<std::string_view> folders)
			{
				return std::ranges::any_of(folders, [path](const std::string_view folder)
				{ return path.find(folder) != std::string_view::npos; });
			};
			if constexpr (windows_host) return in({"/posix/", "/linux/", "/macos/", "/mac/", "/darwin/", "/x11/"});
			else return in({"/win/", "/win32/", "/windows/"});
		}

		// The definitions of what was found declared, which are in sources nothing includes: the same name in the same
		// scope
		std::vector<symbol> with_other_halves(std::vector<symbol> found, const std::vector<symbol>& all) const
		{
			const auto count = found.size();
			for (const auto& s : all)
			{
				const auto same = [&](const symbol& o)
				{
					return o.file == s.file && o.line == s.line;
				};
				if (std::ranges::any_of(found, same)) continue;
				for (size_t k = 0; k < count; ++k)
				{
					if (found[k].kind == s.kind && idx.scope_of(found[k]) == idx.scope_of(s))
					{
						found.push_back(s);
						break;
					}
				}
			}
			return found;
		}

		// A name written alone: a member of the class whose method it is in, then what the namespaces the code is in
		// declare - innermost first - and the file sees, then anything the file sees, then a guess
		std::vector<symbol> unqualified(const context& ctx, const std::string_view name, resolution::basis& basis)
		{
			if (!ctx.cls.empty())
			{
				if (auto members = members_of(ctx.cls, name); !members.empty())
				{
					basis = resolution::basis::member;
					return members;
				}
			}
			const auto all = idx.find(name);
			if (all.empty()) return {};
			for (std::string_view scope = ctx.scope;;)
			{
				std::vector<symbol> here;
				for (const auto& s : all)
					if (idx.scope_of(s) == scope && sees(ctx.file, s.file)) here.push_back(s);
				if (!here.empty())
				{
					basis = resolution::basis::visible;
					return with_other_halves(std::move(here), all);
				}
				if (scope.empty()) break;
				scope = qualifier_part(scope);
			}
			std::vector<symbol> seen;
			for (const auto& s : all)
				if (sees(ctx.file, s.file)) seen.push_back(s);
			if (!seen.empty())
			{
				basis = resolution::basis::visible;
				return with_other_halves(std::move(seen), all);
			}
			// Nothing the file sees declares it. A guess, in the file's own language and its folder, is never a variable
			// - a name the file does not see that is one is likelier a local the scan missed than a member of another
			// class - nor a namespace, whose block elsewhere is no place to go
			std::vector<symbol> guess;
			const auto lang = idx.file_language(ctx.file);
			for (const auto& s : all)
				if (s.kind != symbol_kind::variable && s.kind != symbol_kind::name_space &&
				    idx.file_language(s.file) == lang && near(s.file))
					guess.push_back(s);
			basis = guess.empty() ? resolution::basis::none : resolution::basis::guessed;
			return guess;
		}

		// A name after a qualifier: a class's member - its bases searched - or what the qualifier's scope declares. std is
		// the standard library's, which is never inside another namespace
		std::vector<symbol> qualified(const context& ctx, std::string_view qualifier, const std::string_view name,
		                              resolution::basis& basis)
		{
			std::string global;
			if (qualifier == "std" || qualifier.starts_with("std::"))
			{
				global = "::" + std::string(qualifier);
				qualifier = global;
			}
			if (!qualifier.empty() && !qualifier.starts_with("::"))
			{
				const type_ref named{std::string(last_part(qualifier)),
				                     std::string(qualifier_part(qualifier)),
				                     {},
				                     false};
				if (const auto cls = class_named(named, ctx.file, ctx.scope))
				{
					if (auto members = members_of(*cls, name); !members.empty())
					{
						basis = resolution::basis::member;
						return members;
					}
				}
			}
			std::vector<symbol> matching_scope;
			for (const auto& s : idx.find(name))
				if (scope_matches(idx.scope_of(s), qualifier)) matching_scope.push_back(s);
			if (matching_scope.empty()) return {};
			std::vector<symbol> seen;
			for (const auto& s : matching_scope)
				if (sees(ctx.file, s.file)) seen.push_back(s);
			if (!seen.empty())
			{
				basis = resolution::basis::visible;
				return with_other_halves(std::move(seen), matching_scope);
			}
			std::erase_if(matching_scope, [this](const symbol& s) { return !near(s.file); });
			basis = matching_scope.empty() ? resolution::basis::none : resolution::basis::guessed;
			return matching_scope;
		}

		//
		// The type of what a member is reached through
		//

		// The type of the local declared at t[d]: as written, for auto what it was given, and for a structured binding
		// its part of what it unpacks
		std::optional<type_ref> local_type(const context& ctx, const size_t d, const int depth)
		{
			const auto& t = *ctx.toks;
			if (d > 0 && (is_punct(t[d - 1], "[") || is_punct(t[d - 1], ","))) return binding_type(ctx, d, depth);
			const auto start = type_start(t, d);
			if (start == npos) return std::nullopt;
			auto i = start;
			auto written = parse_type(t, i, d);
			if (written.name != "auto")
			{
				if (written.name.empty()) return std::nullopt;
				written_in(written, ctx.scope, ctx.file);
				return written;
			}
			if (d + 1 >= t.size()) return std::nullopt;
			const auto range_for = is_punct(t[d + 1], ":");
			if (!is_punct(t[d + 1], "=") && !range_for) return std::nullopt;
			// What it is given, up to where its declarator ends
			auto end = d + 2;
			for (auto nest = 0; end < t.size(); ++end)
			{
				if (is_punct(t[end], "(") || is_punct(t[end], "[") || is_punct(t[end], "{")) ++nest;
				else if (is_punct(t[end], ")") || is_punct(t[end], "]") || is_punct(t[end], "}"))
				{
					if (nest == 0) break;
					--nest;
				}
				else if (nest == 0 && (is_punct(t[end], ";") || is_punct(t[end], ","))) break;
			}
			if (end <= d + 2) return std::nullopt;
			auto value = expression_type(ctx, d + 2, end, depth + 1);
			if (!value) return std::nullopt;
			if (!range_for) return value;
			// The elements of what a range-for walks
			const auto elements = unalias(*value, ctx.file, ctx.scope, depth);
			if (is_sequence(elements.name) && !elements.args.empty()) return elements.args.front();
			return std::nullopt;
		}

		// The k-th name of a structured binding, the one at t[d]: of auto [k, v] = pair, a pair's k-th type; of
		// auto& [k, v] : map, the map's key or value; of one over pairs, their k-th type
		std::optional<type_ref> binding_type(const context& ctx, const size_t d, const int depth)
		{
			const auto& t = *ctx.toks;
			size_t k = 0;
			auto open = d;
			while (open > 0 && !is_punct(t[open], "["))
			{
				if (is_punct(t[open], ",")) ++k;
				--open;
			}
			const auto close = matching(t, open, t.size());
			if (close == npos || close + 2 >= t.size()) return std::nullopt;
			const auto range_for = is_punct(t[close + 1], ":");
			if (!range_for && !is_punct(t[close + 1], "=")) return std::nullopt;
			auto end = close + 2;
			for (auto nest = 0; end < t.size(); ++end)
			{
				if (is_punct(t[end], "(") || is_punct(t[end], "[") || is_punct(t[end], "{")) ++nest;
				else if (is_punct(t[end], ")") || is_punct(t[end], "]") || is_punct(t[end], "}"))
				{
					if (nest == 0) break;
					--nest;
				}
				else if (nest == 0 && is_punct(t[end], ";")) break;
			}
			const auto value = expression_type(ctx, close + 2, end, depth + 1);
			if (!value) return std::nullopt;
			auto whole = unalias(*value, ctx.file, ctx.scope, depth);
			if (range_for)
			{
				if (is_map(whole.name) && whole.args.size() > 1)
					return k < 2 ? std::optional(whole.args[k]) : std::nullopt;
				if (!is_sequence(whole.name) || whole.args.empty()) return std::nullopt;
				whole = unalias(whole.args.front(), ctx.file, ctx.scope, depth);
			}
			if ((whole.name == "pair" || whole.name == "tuple") && k < whole.args.size()) return whole.args[k];
			return std::nullopt;
		}

		// What a pointer or a smart pointer points to
		std::optional<type_ref> pointee(const type_ref& type, const context& ctx, const int depth)
		{
			auto target = unalias(type, ctx.file, ctx.scope, depth);
			if (target.pointer)
			{
				target.pointer = false;
				return target;
			}
			if (is_smart_pointer(target.name) && !target.args.empty()) return target.args.front();
			return std::nullopt;
		}

		// The type of an expression t[from..end): a postfix chain, *p, std::move(x), or a ? b : c by its branches
		std::optional<type_ref> expression_type(const context& ctx, size_t from, size_t end, const int depth)
		{
			if (depth > 8 || from >= end) return std::nullopt;
			const auto& t = *ctx.toks;
			// a ? b : c: what its branches give, the second where it can be told, else the first
			auto question = npos;
			auto colon = npos;
			for (auto k = from, nest = size_t{0}; k < end; ++k)
			{
				if (is_punct(t[k], "(") || is_punct(t[k], "[") || is_punct(t[k], "{")) ++nest;
				else if ((is_punct(t[k], ")") || is_punct(t[k], "]") || is_punct(t[k], "}")) && nest > 0) --nest;
				else if (nest == 0 && is_punct(t[k], "?") && question == npos) question = k;
				else if (nest == 0 && is_punct(t[k], ":") && question != npos && colon == npos) colon = k;
			}
			if (question != npos && colon != npos)
			{
				if (auto value = expression_type(ctx, colon + 1, end, depth + 1)) return value;
				return expression_type(ctx, question + 1, colon, depth + 1);
			}
			// std::move(x) is x
			if (end - from > 4 && t[from].text == "std" && is_punct(t[from + 1], "::") &&
			    is_one_of(t[from + 2].text, {"move", "forward"}) && is_punct(t[from + 3], "("))
				return expression_type(ctx, from + 4, end - 1, depth + 1);
			// *p is what p points to
			if (is_punct(t[from], "*"))
			{
				const auto value = expression_type(ctx, from + 1, end, depth + 1);
				return value ? pointee(*value, ctx, depth) : std::nullopt;
			}
			if (chain_start(t, end - 1) != from) return std::nullopt;
			return evaluate(ctx, from, end - 1, depth + 1);
		}

		// The type of a name read as a value: a local, a member of the class the code is in, or what it names
		std::optional<type_ref> value_type(const context& ctx, const std::string_view qualifier,
		                                   const std::string_view name, const size_t at, const int depth)
		{
			if (qualifier.empty() && ctx.toks && ctx.begin != npos && at != npos)
			{
				const auto local = scan_locals(*ctx.toks, ctx.begin, at, name);
				if (local.found != npos && !local.at_site) return local_type(ctx, local.found, depth);
			}
			auto basis = resolution::basis::none;
			const auto found = qualifier.empty() ? unqualified(ctx, name, basis)
			                                     : qualified(ctx, qualifier, name, basis);
			for (const auto& s : found)
				if (s.kind == symbol_kind::variable || s.kind == symbol_kind::property)
					if (auto type = declared_type(s, depth + 1)) return type;
			return std::nullopt;
		}

		// The type a call gives: what the function returns, or the class a constructor makes
		std::optional<type_ref> call_type(const context& ctx, const std::string_view qualifier,
		                                  const std::string_view name, const int depth)
		{
			auto basis = resolution::basis::none;
			const auto found = qualifier.empty() ? unqualified(ctx, name, basis)
			                                     : qualified(ctx, qualifier, name, basis);
			for (const auto& s : found)
				if (s.kind == symbol_kind::function)
					if (auto type = declared_type(s, depth + 1)) return type;
			for (const auto& s : found)
				if (is_class_kind(s.kind) || s.kind == symbol_kind::type_alias)
				{
					type_ref made{std::string(name), std::string(qualifier), {}, false, {}, 0};
					written_in(made, ctx.scope, ctx.file);
					return made;
				}
			return std::nullopt;
		}

		// The type of a member of a class, read as a value or called - with what a template it is was made with, where
		// the call names them
		std::optional<type_ref> member_type(const std::string& cls, const std::string_view name, const bool called,
		                                    const int depth, const std::vector<type_ref>& given = {})
		{
			for (const auto& s : members_of(cls, name))
			{
				const auto right_kind = called ? s.kind == symbol_kind::function
				                               : s.kind == symbol_kind::variable || s.kind == symbol_kind::property;
				if (!right_kind) continue;
				std::vector<std::string> parameters;
				if (auto type = declared_type(s, depth + 1, given.empty() ? nullptr : &parameters))
				{
					substitute(*type, parameters, given);
					return type;
				}
			}
			return std::nullopt;
		}

		// The type of the postfix expression t[from..to] - a name or this, a call, a cast, the members it reaches and
		// the elements it takes - or none where it cannot be told
		std::optional<type_ref> evaluate(const context& ctx, const size_t from, const size_t to, const int depth)
		{
			if (depth > 8 || from > to || !ctx.toks) return std::nullopt;
			const auto& t = *ctx.toks;
			auto i = from;
			std::optional<type_ref> value;

			if (t[i].text == "this")
			{
				if (ctx.cls.empty()) return std::nullopt;
				value = type_ref{std::string(last_part(ctx.cls)),
				                 std::string(qualifier_part(ctx.cls)),
				                 {},
				                 true,
				                 {},
				                 0};
				++i;
			}
			else if (is_name(t[i]) || is_punct(t[i], "::"))
			{
				std::string qualifier = is_punct(t[i], "::") ? "::" : "";
				if (!qualifier.empty()) ++i;
				std::string_view name;
				auto arguments = npos;
				while (i <= to && is_name(t[i]))
				{
					if (!name.empty())
					{
						if (!qualifier.empty() && qualifier != "::") qualifier += "::";
						qualifier += name;
					}
					name = t[i].text;
					const auto at = i++;
					arguments = npos;
					if (i <= to && is_punct(t[i], "<"))
					{
						const auto close = matching(t, i, to + 1);
						if (close != npos && close + 1 <= to && is_punct(t[close + 1], "("))
						{
							arguments = i;
							i = close + 1;
						}
					}
					if (i + 1 <= to && is_punct(t[i], "::") && is_name(t[i + 1]))
					{
						++i;
						continue;
					}
					if (i <= to && is_punct(t[i], "("))
					{
						const auto close = matching(t, i, to + 1);
						if (close == npos) return std::nullopt;
						if (arguments != npos &&
						    is_one_of(name, {"static_cast", "dynamic_cast", "reinterpret_cast", "const_cast",
						                     "static_pointer_cast", "dynamic_pointer_cast", "make_unique",
						                     "make_shared", "allocate_shared"}))
						{
							auto k = arguments + 1;
							auto made = parse_type(t, k, to + 1);
							written_in(made, ctx.scope, ctx.file);
							if (name == "make_unique")
								value = type_ref{"unique_ptr", "std", {std::move(made)}, false, {}, 0};
							else if (name.ends_with("pointer_cast") || name.ends_with("_shared"))
								value = type_ref{"shared_ptr", "std", {std::move(made)}, false, {}, 0};
							else value = std::move(made);
						}
						else value = call_type(ctx, qualifier, name, depth);
						i = close + 1;
					}
					else if (i <= to && is_punct(t[i], "{"))
					{
						const auto close = matching(t, i, to + 1);
						if (close == npos) return std::nullopt;
						type_ref made{std::string(name),
						              qualifier == "::" ? std::string{} : qualifier,
						              {},
						              false,
						              {},
						              0};
						written_in(made, ctx.scope, ctx.file);
						value = std::move(made);
						i = close + 1;
					}
					else value = value_type(ctx, qualifier, name, at, depth);
					break;
				}
			}
			else if (is_punct(t[i], "("))
			{
				// (expression) is what it holds: (*p)[i], (a ? b : c).x
				const auto close = matching(t, i, to + 1);
				if (close == npos) return std::nullopt;
				value = expression_type(ctx, i + 1, close, depth + 1);
				i = close + 1;
			}
			if (!value) return std::nullopt;

			while (value && i <= to)
			{
				if ((is_punct(t[i], ".") || is_punct(t[i], "->")) && i + 1 <= to && is_name(t[i + 1]))
				{
					const auto cls = class_for_access(*value, is_punct(t[i], "->"), ctx.file, ctx.scope);
					if (!cls) return std::nullopt;
					const auto member = t[i + 1].text;
					i += 2;
					// as<change_row>(): what the template it calls is made with
					std::vector<type_ref> given;
					if (i <= to && is_punct(t[i], "<"))
					{
						const auto close = matching(t, i, to + 1);
						if (close == npos || close + 1 > to || !is_punct(t[close + 1], "(")) return std::nullopt;
						given = parse_arguments(t, i, close, 0);
						for (auto& arg : given) written_in(arg, ctx.scope, ctx.file);
						i = close + 1;
					}
					const auto called = i <= to && is_punct(t[i], "(");
					value = member_type(*cls, member, called, depth, given);
					if (called)
					{
						const auto close = matching(t, i, to + 1);
						if (close == npos) return std::nullopt;
						i = close + 1;
					}
				}
				else if (is_punct(t[i], "["))
				{
					const auto close = matching(t, i, to + 1);
					if (close == npos) return std::nullopt;
					i = close + 1;
					auto container = unalias(*value, ctx.file, ctx.scope, depth);
					if (container.pointer)
					{
						container.pointer = false;
						value = std::move(container);
					}
					else if (is_sequence(container.name) && !container.args.empty()) value = container.args.front();
					else if (is_map(container.name) && container.args.size() > 1) value = container.args[1];
					// A class's own [] gives what its operator[] returns
					else if (const auto cls = class_for_access(container, false, ctx.file, ctx.scope))
						value = member_type(*cls, "operator[]", true, depth);
					else return std::nullopt;
				}
				else return std::nullopt;
			}
			return value;
		}

		//
		// The context a name is in, and the name itself
		//

		std::optional<symbol> declared_at(const uint32_t file, const uint32_t line, const uint32_t column) const
		{
			for (const auto& s : idx.in_file(file))
				if (s.line == line && s.column == column) return s;
			return std::nullopt;
		}

		resolution resolve(const uint32_t file, const uint32_t line, const uint32_t column)
		{
			resolution res;
			const auto text = read(file);
			if (text.empty()) return res;
			const auto& lines = line_starts(file, text);
			if (line >= lines.size()) return res;
			const auto at = lines[line] + column;
			auto end = at;
			while (end < text.size() && is_name_byte(text[end])) ++end;
			if (end == at || (text[at] >= '0' && text[at] <= '9')) return res;
			const auto name = text.substr(at, end - at);
			// The standard library's namespace is not in the folder, whatever opens it to specialise a template
			if (name == "std") return res;

			// A name the index declares here leads to its other half: the same name in the same scope, of its kind,
			// a definition's declaration and a declaration's definition, the same overload's first. A namespace's
			// other blocks are no place to go
			if (const auto here = declared_at(file, line, column))
			{
				res.at_declaration = true;
				if (here->kind == symbol_kind::name_space) return res;
				res.found = resolution::basis::visible;
				const auto scope = idx.scope_of(*here);
				const auto function = here->kind == symbol_kind::function;
				for (const auto& s : idx.find(name))
					if ((s.file != here->file || s.line != here->line) && idx.scope_of(s) == scope &&
					    (s.kind == symbol_kind::function) == function)
						res.candidates.push_back(s);
				rank(res.candidates, file, function ? parameter_range(*here).second : -1,
				     (here->flags & symbol_flag::definition) == 0);
				return res;
			}

			// The function and the class it is in, and the scope
			context ctx;
			ctx.file = file;
			std::optional<symbol> function;
			std::optional<symbol> innermost;
			const auto later = [](const std::optional<symbol>& held, const symbol& s)
			{
				return !held || s.line > held->line || (s.line == held->line && s.column > held->column);
			};
			for (const auto& s : idx.in_file(file))
			{
				if (s.line > line) continue;
				// One written on a single line holds what is after its name on it
				const auto holds = s.end_line > s.line ? line <= s.end_line : s.line == line && s.column < column;
				if (!holds) continue;
				if (s.kind == symbol_kind::function)
				{
					if ((s.flags & symbol_flag::definition) != 0 && later(function, s)) function = s;
				}
				else if ((is_class_kind(s.kind) || s.kind == symbol_kind::name_space) && later(innermost, s))
					innermost = s;
			}
			if (function)
			{
				ctx.scope = std::string(idx.scope_of(*function));
				if (idx.is_class_scope(ctx.scope)) ctx.cls = ctx.scope;
			}
			else if (innermost)
			{
				ctx.scope = idx.qualified_name(*innermost);
				if (is_class_kind(innermost->kind)) ctx.cls = ctx.scope;
			}

			// The code from the function's start - or near the name, in a long one or outside one - to past the name
			auto first = line > 0 ? line - 1 : 0u;
			if (function && function->line <= line && lines[line] - lines[function->line] <= max_local_scan_bytes)
				first = function->line;
			const auto last = std::min<size_t>(line + 3, lines.size());
			const auto toks = scan(text, lines, first, last < lines.size() ? lines[last] : text.size());
			const auto site = token_at(toks, line, column);
			ctx.toks = &toks;
			if (function && first == function->line)
				if (const auto begin = token_at(toks, function->line, function->column); begin != npos)
					ctx.begin = begin + 1;

			// Ranked as a use: a definition first, an overload taking as many arguments as are given before others. A
			// namespace written before :: is only a qualifier, whose block elsewhere is no place to go
			const auto arguments = site != npos && site + 1 < toks.size() && is_punct(toks[site + 1], "(")
			                           ? argument_count(toks, site + 1)
			                           : -1;
			const auto qualifies = site != npos && site + 1 < toks.size() && is_punct(toks[site + 1], "::");
			const auto ranked = [&]
			{
				if (qualifies)
					std::erase_if(res.candidates, [](const symbol& s) { return s.kind == symbol_kind::name_space; });
				if (res.candidates.empty()) res.found = resolution::basis::none;
				rank(res.candidates, file, arguments, true);
				return res;
			};

			if (site == npos || toks[site].in_directive)
			{
				res.candidates = unqualified(ctx, name, res.found);
				return ranked();
			}

			// Reached through something: a member of its class
			if (site >= 2 && (is_punct(toks[site - 1], ".") || is_punct(toks[site - 1], "->")))
			{
				// .name = in a braced list designates a member of what is being made, which is not known here
				if (is_punct(toks[site - 1], ".") && (is_punct(toks[site - 2], "{") || is_punct(toks[site - 2], ",")))
					return res;
				const auto arrow = is_punct(toks[site - 1], "->");
				if (const auto start = chain_start(toks, site - 2); start != npos)
				{
					if (const auto type = evaluate(ctx, start, site - 2, 0))
					{
						if (const auto cls = class_for_access(*type, arrow, file, ctx.scope))
						{
							if (auto members = members_of(*cls, name); !members.empty())
							{
								res.found = resolution::basis::member;
								res.candidates = with_other_halves(std::move(members), idx.find(name));
								return ranked();
							}
						}
						// What it is reached through is known, and is no class the folder declares with such a
						// member - the standard library's, or a library's outside the folder: nothing here is it
						return res;
					}
				}
				// What it is reached through is not known: a member of a class the file sees, unless the name is one
				// the standard library's types all have
				if (is_standard_member(name)) return res;
				const auto lang = idx.file_language(file);
				for (const auto& s : idx.find(name))
					if (s.kind != symbol_kind::name_space && idx.file_language(s.file) == lang &&
					    idx.is_class_scope(idx.scope_of(s)) && sees(file, s.file))
						res.candidates.push_back(s);
				if (!res.candidates.empty())
				{
					res.found = resolution::basis::guessed;
					res.ambiguous = spans_scopes(res.candidates);
					res.candidates = with_other_halves(std::move(res.candidates), idx.find(name));
				}
				return ranked();
			}

			// Qualified: what the qualifier names declares it
			if (site >= 1 && is_punct(toks[site - 1], "::"))
			{
				const auto line_end = line + 1 < lines.size() ? lines[line + 1] : text.size();
				auto member = false;
				const auto qualifier = qualifier_before(text.substr(lines[line], line_end - lines[line]), column,
				                                        member);
				res.candidates = qualified(ctx, qualifier, name, res.found);
				return ranked();
			}

			// A local or a parameter of the function it is in
			if (ctx.begin != npos)
			{
				const auto local = scan_locals(toks, ctx.begin, site, name);
				if (local.found != npos)
				{
					res.found = resolution::basis::local;
					res.at_declaration = local.at_site;
					res.local_line = toks[local.found].line;
					res.local_column = toks[local.found].column;
					return res;
				}
			}

			res.candidates = unqualified(ctx, name, res.found);
			if (res.found == resolution::basis::guessed) res.ambiguous = spans_scopes(res.candidates);
			return ranked();
		}
	};

	resolver::resolver(const index& idx, text_reader read) : _impl(std::make_unique<impl>(idx, std::move(read)))
	{
	}

	resolver::~resolver() = default;

	resolution resolver::resolve(const uint32_t file, const uint32_t line, const uint32_t column)
	{
		return _impl->resolve(file, line, column);
	}

	void resolver::guess_within(const std::string_view folder)
	{
		_impl->home = impl::normal(folder);
		if (!_impl->home.empty() && _impl->home.back() != '/') _impl->home += '/';
	}

	bool resolver::sees(const uint32_t file, const uint32_t other)
	{
		return _impl->sees(file, other);
	}
}
