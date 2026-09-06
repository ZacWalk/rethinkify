// deps.cpp — Reads the dependencies manifests declare, finds the ones a change adds, and asks each one's public
// registry whether it exists, when it was first published and how often it is downloaded.

#include "pch.h"
#include "deps.h"
#include "json.h"
#include "libdesktop/platform/web.h"

namespace deps
{
	namespace
	{
		constexpr auto npos = std::string_view::npos;

		enum class manifest_type : uint8_t
		{
			none,
			cargo,
			package_json,
			msbuild,
			packages_config,
			requirements,
			pyproject,
			vcpkg,
			cmake,
			dd
		};

		constexpr bool is_blank(const char c)
		{
			return c == ' ' || c == '\t' || c == '\r';
		}

		constexpr bool is_alnum(const char c)
		{
			return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
		}

		std::string_view trim(std::string_view s)
		{
			while (!s.empty() && (is_blank(s.front()) || s.front() == '\n')) s.remove_prefix(1);
			while (!s.empty() && (is_blank(s.back()) || s.back() == '\n')) s.remove_suffix(1);
			return s;
		}

		bool iequals(const std::string_view a, const std::string_view b)
		{
			return core::icmp(a, b) == 0;
		}

		bool istarts_with(const std::string_view text, const std::string_view prefix)
		{
			return text.size() >= prefix.size() && iequals(text.substr(0, prefix.size()), prefix);
		}

		bool iends_with(const std::string_view text, const std::string_view suffix)
		{
			return text.size() >= suffix.size() && iequals(text.substr(text.size() - suffix.size()), suffix);
		}

		size_t ifind(const std::string_view text, const std::string_view what, const size_t from = 0)
		{
			if (from >= text.size()) return npos;
			const auto found = core::ifind(text.substr(from), what);
			return found == npos ? npos : from + found;
		}

		int line_at(const std::string_view text, const size_t offset)
		{
			const auto end = text.begin() + static_cast<ptrdiff_t>(std::min(offset, text.size()));
			return static_cast<int>(std::count(text.begin(), end, '\n'));
		}

		std::string_view strip_bom(std::string_view text)
		{
			if (text.starts_with("\xEF\xBB\xBF")) text.remove_prefix(3);
			return text;
		}

		manifest_type manifest_of(const std::string_view path)
		{
			const auto slash = path.find_last_of("/\\");
			const auto name = slash == npos ? path : path.substr(slash + 1);
			if (iequals(name, "Cargo.toml")) return manifest_type::cargo;
			if (iequals(name, "package.json")) return manifest_type::package_json;
			if (iends_with(name, ".csproj") || iends_with(name, ".fsproj") || iequals(name, "Directory.Packages.props"))
				return manifest_type::msbuild;
			if (iequals(name, "packages.config")) return manifest_type::packages_config;
			if (istarts_with(name, "requirements") && iends_with(name, ".txt")) return manifest_type::requirements;
			if (iequals(name, "pyproject.toml")) return manifest_type::pyproject;
			if (iequals(name, "vcpkg.json")) return manifest_type::vcpkg;
			if (iequals(name, "CMakeLists.txt") || iends_with(name, ".cmake")) return manifest_type::cmake;
			if (iequals(name, "dd-dependencies.json")) return manifest_type::dd;
			return manifest_type::none;
		}

		//
		// TOML
		//

		bool is_triple_quote(const std::string_view text, const size_t pos)
		{
			return pos + 2 < text.size() && text[pos + 1] == text[pos] && text[pos + 2] == text[pos];
		}

		// One past the string that opens at pos; an unterminated one-line string ends with its line
		size_t skip_string(const std::string_view text, size_t pos)
		{
			const auto quote = text[pos];
			if (is_triple_quote(text, pos))
			{
				const auto close = text.find(text.substr(pos, 3), pos + 3);
				return close == npos ? text.size() : close + 3;
			}
			for (++pos; pos < text.size(); ++pos)
			{
				const auto c = text[pos];
				if (c == '\\' && quote == '"') ++pos;
				else if (c == quote) return pos + 1;
				else if (c == '\n') return pos;
			}
			return text.size();
		}

		// One past the bracket or brace that closes the one at pos, over strings, comments and lines
		size_t skip_brackets(const std::string_view text, size_t pos)
		{
			auto depth = 0;
			while (pos < text.size())
			{
				const auto c = text[pos];
				if (c == '"' || c == '\'')
				{
					pos = skip_string(text, pos);
					continue;
				}
				if (c == '#')
				{
					pos = text.find('\n', pos);
					if (pos == npos) return text.size();
					continue;
				}
				if (c == '[' || c == '{') ++depth;
				else if ((c == ']' || c == '}') && --depth == 0) return pos + 1;
				++pos;
			}
			return text.size();
		}

		size_t find_outside_quotes(const std::string_view text, size_t pos, const size_t end, const char wanted)
		{
			while (pos < end)
			{
				const auto c = text[pos];
				if (c == wanted) return pos;
				pos = c == '"' || c == '\'' ? skip_string(text, pos) : pos + 1;
			}
			return npos;
		}

		std::string_view unquote_key(std::string_view key)
		{
			key = trim(key);
			if (key.size() >= 2 && (key.front() == '"' || key.front() == '\'') && key.back() == key.front())
				key = key.substr(1, key.size() - 2);
			return key;
		}

		//
		// Manifests
		//

		// A dependency gathered over the lines that declare it: Cargo and Poetry spread one over a table or dotted keys
		struct pending_dependency
		{
			std::string key; // its name in this manifest
			std::string name;
			std::string version;
			int line = -1;
			bool local = false;
		};

		pending_dependency& pending_for(std::vector<pending_dependency>& pending, const std::string_view key,
		                                const int line)
		{
			for (auto& p : pending)
				if (p.key == key) return p;
			auto& p = pending.emplace_back();
			p.key = key;
			p.name = key;
			p.line = line;
			return p;
		}

		// A path or a URL is not the registry's; a package key renames what the registry holds
		void apply_detail(pending_dependency& p, const std::string_view key, const std::string_view value)
		{
			if (value.empty()) return;
			if (key == "version") p.version = toml_string(value);
			else if (key == "path" || key == "url") p.local = true;
			else if (key == "package")
			{
				if (const auto renamed = toml_string(value); !renamed.empty()) p.name = renamed;
			}
		}

		void apply_value(pending_dependency& p, const std::string_view value)
		{
			if (value.starts_with('{'))
			{
				for (const auto detail : {"version", "path", "url", "package"})
					apply_detail(p, detail, toml_inline_value(value, detail));
			}
			else
			{
				p.version = toml_string(value);
			}
		}

		void flush(std::vector<pending_dependency>& pending, const ecosystem eco, std::vector<dependency>& out)
		{
			for (auto& p : pending)
				if (!p.local) out.push_back({eco, std::move(p.name), std::move(p.version), p.line});
			pending.clear();
		}

		bool is_cargo_dependency_table(const std::string_view name)
		{
			return name == "dependencies" || name == "dev-dependencies" || name == "build-dependencies" ||
			       name == "dev_dependencies" || name == "build_dependencies";
		}

		// Whether a table holds Cargo dependencies, under [workspace] or [target.'cfg(...)'] too, and the one dependency
		// it is the table of, [dependencies.serde], or empty for a table of many
		bool cargo_table(const std::string_view table, std::string& own)
		{
			const auto parts = toml_parts(table);
			size_t i = 0;
			if (!parts.empty() && parts[0] == "workspace") i = 1;
			else if (parts.size() >= 2 && parts[0] == "target") i = 2;
			if (i >= parts.size() || !is_cargo_dependency_table(parts[i])) return false;
			if (parts.size() > i + 2) return false;
			own = parts.size() == i + 2 ? parts[i + 1] : std::string_view{};
			return true;
		}

		void read_cargo(const std::string_view text, std::vector<dependency>& out)
		{
			std::vector<pending_dependency> pending;
			std::string own;
			auto in_table = false;
			read_toml(text, [&](const toml_entry& e)
			{
				if (e.key.empty())
				{
					flush(pending, ecosystem::crates, out);
					in_table = !e.array_table && cargo_table(e.table, own);
					if (in_table && !own.empty()) pending_for(pending, own, e.line);
					return;
				}
				if (!in_table) return;
				const auto parts = toml_parts(e.key);
				if (!own.empty())
				{
					if (parts.size() == 1) apply_detail(pending.front(), parts[0], e.value);
					return;
				}
				auto& p = pending_for(pending, parts[0], e.line);
				if (parts.size() == 1) apply_value(p, e.value);
				else if (parts.size() == 2) apply_detail(p, parts[1], e.value);
			});
			flush(pending, ecosystem::crates, out);
		}

		// Where "text" is written as a JSON string at or after from, followed by ':' when it is a key; npos where it is
		// not written plainly. A dependency's line is found this way, as the JSON reader keeps no positions.
		size_t find_json_string(const std::string_view document, const std::string_view text, size_t from,
		                        const bool key)
		{
			if (text.empty()) return npos;
			while ((from = document.find(text, from)) != npos)
			{
				const auto after = from + text.size();
				if (from > 0 && document[from - 1] == '"' && after < document.size() && document[after] == '"')
				{
					if (!key) return from - 1;
					auto colon = after + 1;
					while (colon < document.size() && (is_blank(document[colon]) || document[colon] == '\n')) ++colon;
					if (colon < document.size() && document[colon] == ':') return from - 1;
				}
				from = after;
			}
			return npos;
		}

		// Finds each member of a JSON object in turn, so a name another section also lists is found in its own
		struct json_lines
		{
			std::string_view text;
			size_t cursor = npos;
			int fallback = -1;

			json_lines(const std::string_view document, const std::string_view section) :
				text(document), cursor(find_json_string(document, section, 0, true)),
				fallback(cursor == npos ? -1 : line_at(document, cursor))
			{
			}

			int next(const std::string_view name, const bool key)
			{
				if (cursor == npos) return fallback;
				const auto at = find_json_string(text, name, cursor, key);
				if (at == npos) return fallback;
				cursor = at + 1;
				return line_at(text, at);
			}
		};

		void read_package_json(const std::string_view raw, std::vector<dependency>& out)
		{
			const auto text = strip_bom(raw);
			const auto parsed = json::parse(text);
			if (!parsed || !parsed.root.is_object()) return;

			for (const auto section : {"dependencies", "devDependencies", "peerDependencies", "optionalDependencies"})
			{
				const auto& table = parsed.root[section];
				if (!table.is_object()) continue;
				json_lines lines(text, section);
				for (const auto& m : table.members())
				{
					const auto line = lines.next(m.key, true);
					const auto version = m.val.text();
					if (version.starts_with("file:") || version.starts_with("link:") ||
					    version.starts_with("workspace:") || version.starts_with("portal:"))
						continue;
					dependency d{ecosystem::npm, m.key, std::string(version), line};
					// "alias": "npm:real-name@^1.0" installs real-name
					if (version.starts_with("npm:"))
					{
						const auto spec = version.substr(4);
						const auto at = spec.rfind('@');
						const auto versioned = at != npos && at > 0;
						d.name = spec.substr(0, versioned ? at : spec.size());
						d.version = versioned ? spec.substr(at + 1) : std::string_view{};
					}
					out.push_back(std::move(d));
				}
			}
		}

		// An attribute's value in a start tag, name="value" or name='value', its name in any case
		std::string_view xml_attribute(const std::string_view tag, const std::string_view name)
		{
			for (auto at = ifind(tag, name); at != npos; at = ifind(tag, name, at + name.size()))
			{
				if (at > 0 && !is_blank(tag[at - 1]) && tag[at - 1] != '\n') continue;
				auto i = at + name.size();
				while (i < tag.size() && is_blank(tag[i])) ++i;
				if (i >= tag.size() || tag[i] != '=') continue;
				++i;
				while (i < tag.size() && is_blank(tag[i])) ++i;
				if (i >= tag.size() || (tag[i] != '"' && tag[i] != '\'')) continue;
				const auto close = tag.find(tag[i], i + 1);
				if (close == npos) return {};
				return tag.substr(i + 1, close - i - 1);
			}
			return {};
		}

		// Each start tag of the named elements outside comments: its name, its attributes' text, where it ends and the
		// line it starts on
		void for_each_element(
			const std::string_view text, const std::initializer_list<std::string_view> names,
			const core::function_ref<void(std::string_view name, std::string_view tag, size_t end, int line)> each)
		{
			auto line = 0;
			size_t counted = 0;
			for (auto pos = text.find('<'); pos != npos; pos = text.find('<', pos + 1))
			{
				if (text.substr(pos, 4) == "<!--")
				{
					const auto close = text.find("-->", pos + 4);
					if (close == npos) return;
					pos = close + 2;
					continue;
				}
				auto name_end = pos + 1;
				while (name_end < text.size() && (is_alnum(text[name_end]) || text[name_end] == '.')) ++name_end;
				const auto name = text.substr(pos + 1, name_end - pos - 1);
				if (std::ranges::none_of(names, [&](const std::string_view n) { return iequals(n, name); })) continue;
				const auto close = text.find('>', name_end);
				if (close == npos) return;
				line += static_cast<int>(std::count(text.begin() + static_cast<ptrdiff_t>(counted),
				                                    text.begin() + static_cast<ptrdiff_t>(pos), '\n'));
				counted = pos;
				each(name, trim(text.substr(name_end, close - name_end)), close + 1, line);
				pos = close;
			}
		}

		void read_msbuild(const std::string_view text, std::vector<dependency>& out)
		{
			for_each_element(text, {"PackageReference", "PackageVersion", "GlobalPackageReference"},
			                 [&](const std::string_view element, const std::string_view tag, const size_t end,
			                     const int line)
			{
				// Update= and Remove= change a reference made elsewhere
				const auto name = trim(xml_attribute(tag, "Include"));
				if (name.empty()) return;
				auto version = xml_attribute(tag, "Version");
				if (version.empty()) version = xml_attribute(tag, "VersionOverride");
				if (version.empty() && !tag.ends_with('/'))
				{
					const auto body = text.substr(end, ifind(text, std::format("</{}", element), end) - end);
					if (const auto open = ifind(body, "<Version>"); open != npos)
					{
						const auto from = open + 9;
						version = body.substr(from, body.find('<', from) - from);
					}
				}
				out.push_back({ecosystem::nuget, std::string(name), std::string(trim(version)), line});
			});
		}

		void read_packages_config(const std::string_view text, std::vector<dependency>& out)
		{
			for_each_element(text, {"package"},
			                 [&](std::string_view, const std::string_view tag, size_t, const int line)
			{
				if (const auto id = trim(xml_attribute(tag, "id")); !id.empty())
					out.push_back(
						{ecosystem::nuget, std::string(id), std::string(xml_attribute(tag, "version")), line});
			});
		}

		// A PEP 508 requirement as requirements files and pyproject.toml write one: name[extras] specifiers ; markers.
		// A direct reference (name @ url), a URL, an archive or a local path names nothing the registry holds.
		bool parse_requirement(std::string_view s, std::string& name, std::string& version)
		{
			s = trim(s);
			if (s.ends_with('\\')) s = trim(s.substr(0, s.size() - 1));
			if (s.empty() || !is_alnum(s.front()) || s.contains("://") || s.contains('\\') ||
			    (s.size() > 1 && s[1] == ':'))
				return false;
			size_t end = 0;
			while (end < s.size() && (is_alnum(s[end]) || s[end] == '.' || s[end] == '_' || s[end] == '-')) ++end;
			const auto n = s.substr(0, end);
			for (const auto archive : {".whl", ".zip", ".tar.gz", ".tgz", ".egg"})
				if (iends_with(n, archive)) return false;

			auto rest = trim(s.substr(end));
			if (rest.starts_with('['))
			{
				const auto close = rest.find(']');
				rest = close == npos ? std::string_view{} : trim(rest.substr(close + 1));
			}
			if (const auto semicolon = rest.find(';'); semicolon != npos) rest = trim(rest.substr(0, semicolon));
			if (const auto option = rest.find(" -"); option != npos) rest = trim(rest.substr(0, option));
			if (rest.starts_with('(') && rest.ends_with(')')) rest = trim(rest.substr(1, rest.size() - 2));
			if (!rest.empty() && !std::string_view("=<>!~").contains(rest.front())) return false;
			name = n;
			version = rest;
			return true;
		}

		void read_requirements(const std::string_view text, std::vector<dependency>& out)
		{
			auto line = 0;
			for (size_t pos = 0; pos < text.size(); ++line)
			{
				const auto newline = text.find('\n', pos);
				auto s = text.substr(pos, newline == npos ? npos : newline - pos);
				pos = newline == npos ? text.size() : newline + 1;
				if (const auto hash = s.find('#'); hash != npos && (hash == 0 || is_blank(s[hash - 1])))
					s = s.substr(0, hash);
				s = trim(s);
				std::string name, version;
				if (!s.starts_with('-') && parse_requirement(s, name, version))
					out.push_back({ecosystem::pypi, std::move(name), std::move(version), line});
			}
		}

		void add_requirements(const toml_entry& e, std::vector<dependency>& out)
		{
			toml_strings(e.value, [&](const std::string_view s, const size_t offset)
			{
				std::string name, version;
				if (parse_requirement(s, name, version))
					out.push_back(
						{ecosystem::pypi, std::move(name), std::move(version), e.line + line_at(e.value, offset)});
			});
		}

		void read_pyproject(const std::string_view text, std::vector<dependency>& out)
		{
			enum class place : uint8_t
			{
				none,
				project,
				arrays, // [project.optional-dependencies] and [dependency-groups]: arrays of requirements
				poetry
			};

			std::vector<pending_dependency> pending;
			auto where = place::none;
			read_toml(text, [&](const toml_entry& e)
			{
				if (e.key.empty())
				{
					flush(pending, ecosystem::pypi, out);
					const auto t = toml_parts(e.table);
					const auto poetry_group = t.size() == 5 && t[2] == "group" && t[4] == "dependencies";
					const auto poetry = t.size() >= 3 && t[0] == "tool" && t[1] == "poetry" &&
					                    (poetry_group ||
					                     (t.size() == 3 && (t[2] == "dependencies" || t[2] == "dev-dependencies")));
					if (t.size() == 1 && t[0] == "project") where = place::project;
					else if ((t.size() == 2 && t[0] == "project" && t[1] == "optional-dependencies") ||
					         (t.size() == 1 && t[0] == "dependency-groups"))
						where = place::arrays;
					else where = poetry ? place::poetry : place::none;
					return;
				}
				const auto parts = toml_parts(e.key);
				if (where == place::project && parts.size() == 1 && parts[0] == "dependencies")
					add_requirements(e, out);
				else if (where == place::arrays && parts.size() == 1) add_requirements(e, out);
				else if (where == place::poetry && parts[0] != "python")
				{
					auto& p = pending_for(pending, parts[0], e.line);
					if (parts.size() == 1 && !e.value.starts_with('[')) apply_value(p, e.value);
					else if (parts.size() == 2) apply_detail(p, parts[1], e.value);
				}
			});
			flush(pending, ecosystem::pypi, out);
		}

		void read_vcpkg(const std::string_view raw, std::vector<dependency>& out)
		{
			const auto text = strip_bom(raw);
			const auto parsed = json::parse(text);
			if (!parsed || !parsed.root.is_object()) return;
			json_lines lines(text, "dependencies");
			for (const auto& item : parsed.root["dependencies"].items())
			{
				const auto name = item.is_object() ? item["name"].text() : item.text();
				if (name.empty()) continue;
				const auto line = lines.next(name, false);
				out.push_back({ecosystem::vcpkg, std::string(name), std::string(item["version>="].text()), line});
			}
		}

		void read_dd(const std::string_view raw, std::vector<dependency>& out)
		{
			const auto text = strip_bom(raw);
			const auto parsed = json::parse(text);
			if (!parsed || !parsed.root.is_object()) return;
			json_lines lines(text, "dependencies");
			for (const auto& m : parsed.root["dependencies"].members())
			{
				const auto line = lines.next(m.key, true);
				auto version = m.val["commit"].text();
				if (version.empty()) version = m.val["version"].text();
				out.push_back({ecosystem::dd, m.key, std::string(version), line});
			}
		}

		constexpr bool is_cmake_word(const char c)
		{
			return is_alnum(c) || c == '_';
		}

		// CMake's arguments, one at a time: a quoted or bare word, with comments, lines and the call's end tracked
		struct cmake_reader
		{
			std::string_view text;
			size_t pos = 0;
			int line = 0;

			void step()
			{
				if (text[pos++] == '\n') ++line;
			}

			void skip_comment()
			{
				// A bracket comment, #[[ ... ]] or #[=[ ... ]=], can span lines
				if (text.substr(pos, 2) == "#[")
				{
					auto i = pos + 2;
					while (i < text.size() && text[i] == '=') ++i;
					if (i < text.size() && text[i] == '[')
					{
						const auto close = std::format("]{}]", text.substr(pos + 2, i - pos - 2));
						const auto end = text.find(close, i + 1);
						const auto stop = end == npos ? text.size() : end + close.size();
						while (pos < stop) step();
						return;
					}
				}
				while (pos < text.size() && text[pos] != '\n') ++pos;
			}

			// The next argument before the call's ')', unquoted; empty at the call's end
			std::string_view argument(int& at_line)
			{
				for (;;)
				{
					while (pos < text.size() && (is_blank(text[pos]) || text[pos] == '\n')) step();
					if (pos >= text.size() || text[pos] == ')') return {};
					if (text[pos] != '#') break;
					skip_comment();
				}
				at_line = line;
				const auto start = pos;
				if (text[pos] == '"')
				{
					for (step(); pos < text.size() && text[pos] != '"'; step())
						if (text[pos] == '\\' && pos + 1 < text.size()) step();
					const auto word = text.substr(start + 1, pos - start - 1);
					if (pos < text.size()) step();
					return word;
				}
				while (pos < text.size() && !is_blank(text[pos]) && text[pos] != '\n' && text[pos] != ')' &&
				       text[pos] != '(')
					++pos;
				if (pos == start) ++pos;
				return text.substr(start, pos - start);
			}
		};

		// FetchContent_Declare(name ...) and ExternalProject_Add(name ...); find_package finds what is installed and
		// adds nothing
		void read_cmake(const std::string_view text, std::vector<dependency>& out)
		{
			cmake_reader r{text, 0, 0};
			while (r.pos < text.size())
			{
				const auto c = text[r.pos];
				if (c == '#')
				{
					r.skip_comment();
					continue;
				}
				if (c == '"')
				{
					for (r.step(); r.pos < text.size() && text[r.pos] != '"'; r.step())
						if (text[r.pos] == '\\' && r.pos + 1 < text.size()) r.step();
					if (r.pos < text.size()) r.step();
					continue;
				}
				if (!is_cmake_word(c) || (r.pos > 0 && is_cmake_word(text[r.pos - 1])))
				{
					r.step();
					continue;
				}
				const auto start = r.pos;
				while (r.pos < text.size() && is_cmake_word(text[r.pos])) ++r.pos;
				const auto word = text.substr(start, r.pos - start);
				if (!iequals(word, "FetchContent_Declare") && !iequals(word, "ExternalProject_Add")) continue;
				while (r.pos < text.size() && is_blank(text[r.pos])) ++r.pos;
				if (r.pos >= text.size() || text[r.pos] != '(') continue;
				++r.pos;

				auto line = r.line;
				const auto name = r.argument(line);
				if (name.empty()) continue;
				std::string_view tag;
				auto ignored = 0;
				for (auto arg = r.argument(ignored); !arg.empty(); arg = r.argument(ignored))
					if (arg == "GIT_TAG") tag = r.argument(ignored);
				out.push_back({ecosystem::cmake, std::string(name), std::string(tag), line});
			}
		}

		// The names a registry takes for one: PyPI folds case and runs of - _ . (PEP 503), NuGet and CMake fold case
		std::string identity(const dependency& d)
		{
			std::string key(1, static_cast<char>('a' + static_cast<int>(d.eco)));
			key += ':';
			if (d.eco == ecosystem::pypi)
			{
				for (const auto c : d.name)
				{
					if (c == '-' || c == '_' || c == '.')
					{
						if (!key.ends_with('-')) key += '-';
					}
					else
					{
						key += static_cast<char>(core::to_lower(c));
					}
				}
			}
			else if (d.eco == ecosystem::nuget || d.eco == ecosystem::cmake)
			{
				key += core::to_lower(d.name);
			}
			else
			{
				key += d.name;
			}
			return key;
		}

		// A registry's own spelling of names, so no name a manifest gives can reach another path on its host
		bool is_registry_name(const ecosystem e, const std::string_view name)
		{
			const auto plain = [](const std::string_view s, const std::string_view extra)
			{
				return !s.empty() && s.size() <= 214 && s.front() != '.' &&
				       std::ranges::all_of(s, [&](const char c) { return is_alnum(c) || extra.contains(c); });
			};
			switch (e)
			{
			case ecosystem::crates: return plain(name, "_-");
			case ecosystem::pypi:
			case ecosystem::nuget: return plain(name, "._-");
			case ecosystem::npm:
				if (name.starts_with('@'))
				{
					const auto slash = name.find('/');
					return slash != npos && plain(name.substr(1, slash - 1), "._-~") &&
					       plain(name.substr(slash + 1), "._-~");
				}
				return plain(name, "._-~");
			default: return false;
			}
		}
	}

	std::string_view ecosystem_name(const ecosystem e)
	{
		switch (e)
		{
		case ecosystem::crates: return "crates.io";
		case ecosystem::npm: return "npm";
		case ecosystem::pypi: return "PyPI";
		case ecosystem::nuget: return "NuGet";
		case ecosystem::vcpkg: return "vcpkg";
		case ecosystem::cmake: return "CMake";
		case ecosystem::dd: return "dd";
		}
		return {};
	}

	bool is_dependency_manifest(const std::string_view file_name)
	{
		return manifest_of(file_name) != manifest_type::none;
	}

	std::vector<dependency> read_dependencies(const std::string_view file_name, const std::string_view text)
	{
		std::vector<dependency> out;
		switch (manifest_of(file_name))
		{
		case manifest_type::cargo: read_cargo(text, out); break;
		case manifest_type::package_json: read_package_json(text, out); break;
		case manifest_type::msbuild: read_msbuild(text, out); break;
		case manifest_type::packages_config: read_packages_config(text, out); break;
		case manifest_type::requirements: read_requirements(text, out); break;
		case manifest_type::pyproject: read_pyproject(text, out); break;
		case manifest_type::vcpkg: read_vcpkg(text, out); break;
		case manifest_type::cmake: read_cmake(text, out); break;
		case manifest_type::dd: read_dd(text, out); break;
		case manifest_type::none: break;
		}
		return out;
	}

	std::vector<dependency> added_dependencies(const std::string_view file_name, const std::string_view baseline,
	                                           const std::string_view current)
	{
		std::unordered_set<std::string> seen;
		for (const auto& d : read_dependencies(file_name, baseline)) seen.insert(identity(d));
		std::vector<dependency> added;
		for (auto& d : read_dependencies(file_name, current))
			if (seen.insert(identity(d)).second) added.push_back(std::move(d));
		return added;
	}

	bool can_check_online(const ecosystem e)
	{
		return e == ecosystem::crates || e == ecosystem::npm || e == ecosystem::pypi || e == ecosystem::nuget;
	}

	std::string registry_url(const ecosystem e, const std::string_view name)
	{
		if (!is_registry_name(e, name)) return {};
		switch (e)
		{
		case ecosystem::crates: return std::format("https://crates.io/api/v1/crates/{}", name);
		case ecosystem::npm:
			if (const auto slash = name.find('/'); slash != npos)
				return std::format("https://registry.npmjs.org/{}%2F{}", name.substr(0, slash), name.substr(slash + 1));
			return std::format("https://registry.npmjs.org/{}", name);
		case ecosystem::pypi: return std::format("https://pypi.org/pypi/{}/json", name);
		case ecosystem::nuget:
			return std::format("https://api.nuget.org/v3-flatcontainer/{}/index.json", core::to_lower(name));
		default: return {};
		}
	}

	verdict parse_registry_response(const ecosystem e, const int status, const std::string_view body)
	{
		verdict v;
		if (status == 404)
		{
			v.checked = true;
			return v;
		}
		if (status != 200)
		{
			v.error = status == 0 ? std::string("no answer") : std::format("HTTP {}", status);
			return v;
		}
		v.checked = true;
		v.exists = true;

		const auto parsed = json::parse(strip_bom(body));
		if (!parsed || !parsed.root.is_object()) return v;
		const auto& root = parsed.root;
		switch (e)
		{
		case ecosystem::crates:
		{
			const auto& crate = root["crate"];
			v.created_day = iso_day(crate["created_at"].text());
			if (crate["downloads"].is_number()) v.downloads = crate["downloads"].integer(-1);
			break;
		}
		case ecosystem::npm:
		{
			const auto& time = root["time"];
			// An unpublished package keeps a document that says so, with nothing left to install
			if (time.contains("unpublished") && !root["versions"].is_object()) v.exists = false;
			v.created_day = iso_day(time["created"].text());
			break;
		}
		case ecosystem::pypi:
		{
			std::string_view first;
			for (const auto& release : root["releases"].members())
			{
				for (const auto& file : release.val.items())
				{
					const auto uploaded = file["upload_time"].text();
					if (uploaded.size() >= 10 && (first.empty() || uploaded < first)) first = uploaded;
				}
			}
			v.created_day = iso_day(first);
			break;
		}
		default: break;
		}
		return v;
	}

	verdict check_online(const ecosystem e, const std::string_view name)
	{
		verdict v;
		if (!can_check_online(e))
		{
			v.error = std::format("{} has no public registry to ask", ecosystem_name(e));
			return v;
		}
		const auto url = registry_url(e, name);
		if (url.empty())
		{
			v.error = std::format("{} holds no name spelled '{}'", ecosystem_name(e), name);
			return v;
		}
		const platform::web_params headers{{"User-Agent", "rethinkify (https://rethinkify.com)"},
		                                   {"Accept", "application/json"}};
		const auto response = platform::fetch(url, headers);
		v = parse_registry_response(e, response.status_code, response.body);
		if (response.status_code == 0) v.error = std::format("could not reach {}", ecosystem_name(e));
		return v;
	}

	uint32_t iso_day(const std::string_view text)
	{
		const auto number = [&](const size_t at, const size_t digits)
		{
			auto n = 0;
			for (auto i = at; i < at + digits; ++i)
			{
				if (text[i] < '0' || text[i] > '9') return -1;
				n = n * 10 + (text[i] - '0');
			}
			return n;
		};
		if (text.size() < 10 || text[4] != '-' || text[7] != '-') return 0;
		const auto year = number(0, 4);
		const auto month = number(5, 2);
		const auto day = number(8, 2);
		if (year < 1601 || month < 1 || month > 12 || day < 1 || day > 31) return 0;
		return core::date_t(year, month, day).to_days();
	}

	void read_toml(const std::string_view text, const core::function_ref<void(const toml_entry&)> each)
	{
		std::string_view table;
		auto array_table = false;
		auto line = 0;
		size_t pos = 0;
		// Lines are counted as pos moves on, over the newlines a multi-line value holds too
		const auto move_to = [&](const size_t next)
		{
			line += static_cast<int>(std::count(text.begin() + static_cast<ptrdiff_t>(pos),
			                                    text.begin() + static_cast<ptrdiff_t>(next), '\n'));
			pos = next;
		};

		while (pos < text.size())
		{
			const auto newline = text.find('\n', pos);
			const auto eol = newline == npos ? text.size() : newline;
			const auto next_line = newline == npos ? text.size() : newline + 1;
			auto start = pos;
			while (start < eol && is_blank(text[start])) ++start;

			if (start == eol || text[start] == '#')
			{
				move_to(next_line);
				continue;
			}

			if (text[start] == '[')
			{
				array_table = start + 1 < eol && text[start + 1] == '[';
				const auto open = start + (array_table ? 2 : 1);
				const auto close = find_outside_quotes(text, open, eol, ']');
				table = trim(text.substr(open, (close == npos ? eol : close) - open));
				each({table, {}, {}, line, array_table});
				move_to(next_line);
				continue;
			}

			const auto equals = find_outside_quotes(text, start, eol, '=');
			if (equals == npos)
			{
				move_to(next_line);
				continue;
			}

			auto value = equals + 1;
			while (value < eol && is_blank(text[value])) ++value;
			auto end = eol;
			if (value < eol && (text[value] == '[' || text[value] == '{'))
			{
				end = skip_brackets(text, value);
			}
			else if (value < eol && (text[value] == '"' || text[value] == '\'') && is_triple_quote(text, value))
			{
				end = skip_string(text, value);
			}
			else
			{
				const auto hash = find_outside_quotes(text, value, eol, '#');
				end = hash == npos ? eol : hash;
				while (end > value && is_blank(text[end - 1])) --end;
			}

			each({table, trim(text.substr(start, equals - start)), text.substr(value, end - value), line, array_table});

			if (end <= eol)
			{
				move_to(next_line);
			}
			else
			{
				const auto after = text.find('\n', end);
				move_to(after == npos ? text.size() : after + 1);
			}
		}
	}

	std::vector<std::string_view> toml_parts(const std::string_view dotted)
	{
		std::vector<std::string_view> parts;
		size_t pos = 0;
		for (;;)
		{
			const auto dot = find_outside_quotes(dotted, pos, dotted.size(), '.');
			parts.push_back(unquote_key(dotted.substr(pos, (dot == npos ? dotted.size() : dot) - pos)));
			if (dot == npos) return parts;
			pos = dot + 1;
		}
	}

	std::string_view toml_string(const std::string_view value)
	{
		if (value.empty() || (value.front() != '"' && value.front() != '\'')) return {};
		if (is_triple_quote(value, 0))
		{
			const auto close = value.find(value.substr(0, 3), 3);
			auto body = value.substr(3, close == npos ? npos : close - 3);
			// A newline straight after the opening quotes is not part of the string
			if (body.starts_with("\r\n")) body.remove_prefix(2);
			else if (body.starts_with('\n')) body.remove_prefix(1);
			return body;
		}
		const auto end = skip_string(value, 0);
		if (end < 2 || value[end - 1] != value.front()) return {};
		return value.substr(1, end - 2);
	}

	std::string_view toml_inline_value(const std::string_view table, const std::string_view key)
	{
		if (!table.starts_with('{')) return {};
		const auto end = skip_brackets(table, 0) - 1;
		size_t pos = 1;
		while (pos < end)
		{
			while (pos < end && (is_blank(table[pos]) || table[pos] == '\n' || table[pos] == ',')) ++pos;
			const auto equals = find_outside_quotes(table, pos, end, '=');
			if (equals == npos) return {};
			const auto name = unquote_key(table.substr(pos, equals - pos));
			auto value = equals + 1;
			while (value < end && is_blank(table[value])) ++value;
			auto value_end = value;
			if (value < end && (table[value] == '"' || table[value] == '\'')) value_end = skip_string(table, value);
			else if (value < end && (table[value] == '[' || table[value] == '{'))
				value_end = skip_brackets(table, value);
			else
				while (value_end < end && table[value_end] != ',') ++value_end;
			if (name == key) return trim(table.substr(value, value_end - value));
			pos = value_end;
		}
		return {};
	}

	void toml_strings(const std::string_view array, const core::function_ref<void(std::string_view, size_t)> each)
	{
		if (!array.starts_with('[')) return;
		auto depth = 0;
		size_t pos = 0;
		while (pos < array.size())
		{
			const auto c = array[pos];
			if (c == '"' || c == '\'')
			{
				const auto end = skip_string(array, pos);
				if (depth == 1) each(toml_string(array.substr(pos, end - pos)), pos);
				pos = end;
				continue;
			}
			if (c == '#')
			{
				pos = array.find('\n', pos);
				if (pos == npos) return;
				continue;
			}
			if (c == '[' || c == '{') ++depth;
			else if ((c == ']' || c == '}') && --depth == 0) return;
			++pos;
		}
	}
}
