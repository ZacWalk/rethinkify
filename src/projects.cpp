// projects.cpp — Finds the projects a folder holds from the manifests its index lists, one to a folder by precedence,
// and writes the console command lines that run, build and test each.

#include "pch.h"
#include "projects.h"
#include "deps.h"
#include "json.h"

namespace projects
{
	namespace
	{
		constexpr auto npos = std::string_view::npos;
		constexpr auto skipped = SIZE_MAX;

		enum class manifest : uint8_t
		{
			none,
			dd_ps1,
			dd_sh,
			justfile,
			makefile,
			cmake_lists,
			cmake_presets,
			cargo,
			dotnet_project,
			solution,
			package_json,
			pyproject,
			setup_py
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

		bool iends_with(const std::string_view text, const std::string_view suffix)
		{
			return text.size() > suffix.size() && iequals(text.substr(text.size() - suffix.size()), suffix);
		}

		bool icontains(const std::string_view text, const std::string_view what)
		{
			return core::ifind(text, what) != npos;
		}

		// The line at pos, without its break, moving pos to the next
		std::string_view next_line(const std::string_view text, size_t& pos)
		{
			const auto newline = text.find('\n', pos);
			auto line = text.substr(pos, newline == npos ? npos : newline - pos);
			pos = newline == npos ? text.size() : newline + 1;
			if (line.ends_with('\r')) line.remove_suffix(1);
			return line;
		}

		std::string_view strip_bom(std::string_view text)
		{
			if (text.starts_with("\xEF\xBB\xBF")) text.remove_prefix(3);
			return text;
		}

		core::file_path as_file(const core::folder_path& folder)
		{
			return core::file_path{folder.text().sv()};
		}

		manifest manifest_of(const std::string_view name)
		{
			if (iequals(name, "dd.ps1")) return manifest::dd_ps1;
			if (name == "dd") return manifest::dd_sh;
			if (iequals(name, "justfile") || iequals(name, ".justfile")) return manifest::justfile;
			if (iequals(name, "Makefile") || iequals(name, "GNUmakefile")) return manifest::makefile;
			if (iequals(name, "CMakeLists.txt")) return manifest::cmake_lists;
			if (iequals(name, "CMakePresets.json")) return manifest::cmake_presets;
			if (iequals(name, "Cargo.toml")) return manifest::cargo;
			if (iends_with(name, ".csproj") || iends_with(name, ".fsproj")) return manifest::dotnet_project;
			if (iends_with(name, ".sln")) return manifest::solution;
			if (iequals(name, "package.json")) return manifest::package_json;
			if (iequals(name, "pyproject.toml")) return manifest::pyproject;
			if (iequals(name, "setup.py")) return manifest::setup_py;
			return manifest::none;
		}

		//
		// Command lines
		//

		std::string quote(const shell sh, const std::string_view text)
		{
			return sh == shell::powershell ? powershell_quote(text) : sh_quote(text);
		}

		// A name a manifest gives goes into a command bare only when neither shell reads anything into it, so none can
		// add a command of its own
		std::string word(const shell sh, const std::string_view text)
		{
			const auto bare = !text.empty() && std::ranges::all_of(text, [sh](const char c) {
				return is_alnum(c) || std::string_view("_-.:/=+").contains(c) || (c == '\\' && sh == shell::powershell);
			});
			return bare ? std::string(text) : quote(sh, text);
		}

		// Steps that each run only when the one before succeeded
		std::string chain(const shell sh, const std::initializer_list<std::string_view> steps)
		{
			std::vector<std::string_view> parts;
			for (const auto s : steps)
				if (!s.empty()) parts.push_back(s);
			if (parts.empty()) return {};

			std::string out(parts.back());
			for (auto i = parts.size() - 1; i-- > 0;)
			{
				out = sh == shell::powershell ? std::format("{}; if ($LASTEXITCODE -eq 0) {{ {} }}", parts[i], out)
				                              : std::format("{} && {}", parts[i], out);
			}
			return out;
		}

		// "just · run, build, test": the kind, then the commands it found
		std::string describe(const std::string_view kind, const project& p)
		{
			std::string out(kind);
			auto first = true;
			for (const auto& [name, command] :
			     {std::pair<std::string_view, const std::string&>{"run", p.run}, {"build", p.build}, {"test", p.test}})
			{
				if (command.empty()) continue;
				out += first ? " · " : ", ";
				out += name;
				first = false;
			}
			return out;
		}

		//
		// Manifests
		//

		constexpr bool is_just_name(const char c)
		{
			return is_alnum(c) || c == '_' || c == '-';
		}

		// A just recipe, `name params...:` or `@name:` at a line's start, or an alias to one; `name := value` is a
		// variable
		bool has_just_recipe(const std::string_view text, const std::string_view recipe)
		{
			for (size_t pos = 0; pos < text.size();)
			{
				auto line = next_line(text, pos);
				if (line.starts_with("alias ") || line.starts_with("alias\t"))
				{
					const auto alias = trim(line.substr(6));
					if (alias.starts_with(recipe) && trim(alias.substr(recipe.size())).starts_with(":=")) return true;
					continue;
				}
				if (line.starts_with('@')) line.remove_prefix(1);
				if (!line.starts_with(recipe)) continue;
				const auto rest = line.substr(recipe.size());
				if (!rest.empty() && is_just_name(rest.front())) continue;
				char quote = 0;
				for (size_t i = 0; i < rest.size(); ++i)
				{
					const auto c = rest[i];
					if (quote != 0)
					{
						if (c == quote) quote = 0;
					}
					else if (c == '"' || c == '\'') quote = c;
					else if (c == '#') break;
					else if (c == ':') return i + 1 >= rest.size() || rest[i + 1] != '=';
				}
			}
			return false;
		}

		struct make_targets
		{
			bool any = false;
			bool run = false;
			bool build = false;
			bool all = false;
			bool test = false;
			bool check = false;
			bool all_first = false;
		};

		// The explicit targets a Makefile names at its lines' starts; a pattern, a variable's expansion or a special
		// .TARGET is none, and an assignment, x := y or x = a:b, is not a rule
		make_targets read_make_targets(const std::string_view text)
		{
			make_targets t;
			auto in_define = false;
			for (size_t pos = 0; pos < text.size();)
			{
				const auto line = next_line(text, pos);
				const auto trimmed = trim(line);
				if (in_define)
				{
					in_define = !trimmed.starts_with("endef");
					continue;
				}
				if (trimmed.starts_with("define ") || trimmed == "define")
				{
					in_define = true;
					continue;
				}
				if (line.empty() || is_blank(line.front()) || line.front() == '#') continue;
				const auto colon = line.find(':');
				if (colon == npos || line.substr(colon).starts_with(":=") || line.substr(colon).starts_with("::="))
					continue;
				const auto targets = line.substr(0, colon);
				if (targets.contains('=')) continue;
				for (size_t i = 0; i < targets.size();)
				{
					while (i < targets.size() && is_blank(targets[i])) ++i;
					const auto start = i;
					while (i < targets.size() && !is_blank(targets[i])) ++i;
					const auto name = targets.substr(start, i - start);
					if (name.empty() || name.front() == '.' || name.contains('%') || name.contains('$')) continue;
					if (!t.any) t.all_first = name == "all";
					t.any = true;
					if (name == "run") t.run = true;
					else if (name == "build") t.build = true;
					else if (name == "all") t.all = true;
					else if (name == "test") t.test = true;
					else if (name == "check") t.check = true;
				}
			}
			return t;
		}

		// The name a CMakeLists.txt's project() call gives, empty where it is on a later line; none where the file
		// declares no project, as one that add_subdirectory brings in need not
		std::optional<std::string> cmake_project_name(const std::string_view text)
		{
			for (size_t pos = 0; pos < text.size();)
			{
				const auto line = trim(next_line(text, pos));
				if (line.size() < 8 || !iequals(line.substr(0, 7), "project")) continue;
				auto rest = line.substr(7);
				while (!rest.empty() && is_blank(rest.front())) rest.remove_prefix(1);
				if (!rest.starts_with('(')) continue;
				rest = trim(rest.substr(1));
				size_t end = 0;
				while (end < rest.size() && !is_blank(rest[end]) && rest[end] != ')' && rest[end] != '#') ++end;
				auto name = rest.substr(0, end);
				if (name.size() >= 2 && name.front() == '"' && name.back() == '"')
					name = name.substr(1, name.size() - 2);
				return std::string(name);
			}
			return std::nullopt;
		}

		struct cargo_bin
		{
			std::string name;
			std::string path;
		};

		struct cargo_manifest
		{
			std::string name;
			std::string default_run;
			std::vector<cargo_bin> bins;
			std::vector<std::string> exclude;
			bool package = false;
			bool workspace = false;
		};

		std::string relative_path_text(const std::string_view path)
		{
			std::string text(path);
			std::ranges::replace(text, '\\', '/');
			while (text.starts_with("./")) text.erase(0, 2);
			while (text.ends_with('/')) text.pop_back();
			return text;
		}

		cargo_manifest read_cargo_manifest(const std::string_view text)
		{
			cargo_manifest m;
			deps::read_toml(text, [&](const deps::toml_entry& e)
			{
				if (e.key.empty())
				{
					if (e.table == "package") m.package = true;
					else if (e.table == "workspace" || e.table.starts_with("workspace.")) m.workspace = true;
					else if (e.array_table && e.table == "bin") m.bins.emplace_back();
					return;
				}
				if (e.table == "package" && e.key == "name") m.name = deps::toml_string(e.value);
				else if (e.table == "package" && e.key == "default-run") m.default_run = deps::toml_string(e.value);
				else if (e.table == "workspace" && e.key == "exclude")
					deps::toml_strings(e.value, [&](const std::string_view s, size_t)
					{ m.exclude.push_back(relative_path_text(s)); });
				else if (e.array_table && e.table == "bin" && !m.bins.empty() && e.key == "name")
					m.bins.back().name = deps::toml_string(e.value);
				else if (e.array_table && e.table == "bin" && !m.bins.empty() && e.key == "path")
					m.bins.back().path = relative_path_text(deps::toml_string(e.value));
			});
			return m;
		}

		bool is_test_project(const std::string_view text, const std::string_view stem)
		{
			return stem.ends_with("Tests") || stem.ends_with("Test") || icontains(text, "Microsoft.NET.Test.Sdk") ||
			       icontains(text, "<IsTestProject>true");
		}

		// Exe or WinExe for a project that runs: its OutputType says so, or its SDK makes it one by default
		std::string_view runnable_output(const std::string_view text)
		{
			if (const auto open = core::ifind(text, "<OutputType>"); open != npos)
			{
				const auto from = open + 12;
				const auto type = trim(text.substr(from, text.find('<', from) - from));
				if (iequals(type, "Exe")) return "Exe";
				if (iequals(type, "WinExe")) return "WinExe";
				return {};
			}
			if (icontains(text, "Microsoft.NET.Sdk.Web") || icontains(text, "Microsoft.NET.Sdk.Worker") ||
			    icontains(text, "Microsoft.NET.Sdk.BlazorWebAssembly"))
				return "Exe";
			return {};
		}

		// The command that runs a package.json script: npm and bun say run, except for npm's own start and test, and
		// bun's test is its own runner rather than the script
		std::string script_command(const std::string_view manager, const std::string_view script)
		{
			if (manager == "npm")
				return script == "start" || script == "test" ? std::format("npm {}", script)
				                                             : std::format("npm run {}", script);
			if (manager == "bun") return std::format("bun run {}", script);
			return std::format("{} {}", manager, script);
		}

		std::string python_project_name(const std::string_view text)
		{
			std::string name;
			deps::read_toml(text, [&](const deps::toml_entry& e)
			{
				if (name.empty() && e.key == "name" && (e.table == "project" || e.table == "tool.poetry"))
					name = deps::toml_string(e.value);
			});
			return name;
		}

		// setup(name="x", ...) where the name is written as a string
		std::string setup_py_name(const std::string_view text)
		{
			const auto call = text.find("setup(");
			for (auto at = text.find("name", call == npos ? 0 : call); at != npos; at = text.find("name", at + 4))
			{
				if (at > 0 && (is_alnum(text[at - 1]) || text[at - 1] == '_')) continue;
				auto i = at + 4;
				while (i < text.size() && is_blank(text[i])) ++i;
				if (i >= text.size() || text[i] != '=') continue;
				++i;
				while (i < text.size() && is_blank(text[i])) ++i;
				if (i >= text.size() || (text[i] != '"' && text[i] != '\'')) continue;
				const auto close = text.find(text[i], i + 1);
				if (close == npos) return {};
				return std::string(text.substr(i + 1, close - i - 1));
			}
			return {};
		}

		// The module python -m runs for a distribution: its name with - and . as _, or nothing for a name no module has
		std::string module_of(const std::string_view name)
		{
			std::string module;
			for (const auto c : name)
			{
				if (c == '-' || c == '.') module += '_';
				else if (is_alnum(c) || c == '_') module += c;
				else return {};
			}
			return module;
		}

		struct folder_info
		{
			core::folder_path path;
			std::string rel; // below its repository's root
			size_t repo = 0;
			int depth = 0;
			int manifests = 0;
			bool dd_ps1 = false;
			bool dd_sh = false;
			bool cmake_presets = false;
			core::file_path justfile;
			core::file_path makefile;
			core::file_path cmake_lists;
			core::file_path cargo;
			core::file_path package_json;
			core::file_path pyproject;
			core::file_path setup_py;
			std::vector<core::file_path> dotnet_projects;
			std::vector<core::file_path> solutions;

			// Read when first asked, by the folder itself or by a folder below it
			std::optional<bool> cmake_root;
			std::string cmake_name;
			std::optional<cargo_manifest> cargo_info;
		};

		// Paths below a repository in display order, by folder so that a folder's own subfolders follow it
		bool path_before(std::string_view a, std::string_view b)
		{
			for (;;)
			{
				if (a.empty() || b.empty()) return a.empty() && !b.empty();
				const auto end_a = a.find_first_of("/\\");
				const auto end_b = b.find_first_of("/\\");
				if (const auto c = core::icmp(a.substr(0, end_a), b.substr(0, end_b)); c != 0) return c < 0;
				a = end_a == npos ? std::string_view{} : a.substr(end_a + 1);
				b = end_b == npos ? std::string_view{} : b.substr(end_b + 1);
			}
		}

		class detector
		{
		public:
			detector(const detect_input& in, const read_text& read, const file_exists& exists) :
				_in(in), _read(read), _exists(exists)
			{
			}

			std::vector<project> detect()
			{
				gather();
				std::vector<size_t> order(_folders.size());
				for (size_t i = 0; i < order.size(); ++i) order[i] = i;
				std::ranges::sort(order, [this](const size_t a, const size_t b)
				{
					const auto& fa = _folders[a];
					const auto& fb = _folders[b];
					return fa.repo != fb.repo ? fa.repo < fb.repo : path_before(fa.rel, fb.rel);
				});

				std::vector<project> found;
				for (const auto i : order)
					if (auto p = detect_folder(_folders[i])) found.push_back(std::move(*p));
				return found;
			}

		private:
			const detect_input& _in;
			const read_text& _read;
			const file_exists& _exists;
			std::vector<core::folder_path> _roots;
			std::vector<folder_info> _folders;
			std::map<core::folder_path, size_t> _index; // a folder's place in _folders, or skipped

			std::string read(const core::file_path& path) const { return _read ? _read(path) : std::string{}; }
			bool exists(const core::file_path& path) const { return _exists && _exists(path); }

			void gather()
			{
				for (const auto& r : _in.repositories) _roots.emplace_back(r.str());
				for (const auto& m : _in.manifests)
				{
					const auto type = manifest_of(m.name().sv());
					if (type == manifest::none) continue;
					const auto [it, added] = _index.try_emplace(m.folder(), skipped);
					if (added) it->second = add_folder(m.folder());
					if (it->second == skipped) continue;

					auto& f = _folders[it->second];
					++f.manifests;
					switch (type)
					{
					case manifest::dd_ps1: f.dd_ps1 = true; break;
					case manifest::dd_sh: f.dd_sh = true; break;
					case manifest::justfile:
						// just looks for justfile before .justfile
						if (f.justfile.is_empty() || f.justfile.name().sv().starts_with('.')) f.justfile = m;
						break;
					case manifest::makefile:
						// GNU make reads GNUmakefile before Makefile
						if (f.makefile.is_empty() || iequals(m.name().sv(), "GNUmakefile")) f.makefile = m;
						break;
					case manifest::cmake_lists: f.cmake_lists = m; break;
					case manifest::cmake_presets: f.cmake_presets = true; break;
					case manifest::cargo: f.cargo = m; break;
					case manifest::dotnet_project: f.dotnet_projects.push_back(m); break;
					case manifest::solution: f.solutions.push_back(m); break;
					case manifest::package_json: f.package_json = m; break;
					case manifest::pyproject: f.pyproject = m; break;
					case manifest::setup_py: f.setup_py = m; break;
					case manifest::none: break;
					}
				}

				const auto by_name = [](const core::file_path& a, const core::file_path& b)
				{
					return core::icmp(a.name().sv(), b.name().sv()) < 0;
				};
				for (auto& f : _folders)
				{
					std::ranges::sort(f.dotnet_projects, by_name);
					std::ranges::sort(f.solutions, by_name);
				}
			}

			// The deepest repository holding the folder owns it, so a nested repository lists its own projects
			size_t add_folder(const core::folder_path& folder)
			{
				const auto text = folder.text().sv();
				auto best = skipped;
				for (size_t i = 0; i < _roots.size(); ++i)
				{
					const auto root = _roots[i].text().sv();
					if ((best == skipped || root.size() > _roots[best].size()) && core::folder_contains(root, text))
						best = i;
				}
				if (best == skipped) return skipped;

				auto rel = text.substr(std::min(core::path_prefix_length(text, _roots[best].text().sv()), text.size()));
				while (!rel.empty() && core::is_path_sep(rel.front())) rel.remove_prefix(1);
				auto depth = 0;
				for (auto rest = rel; !rest.empty();)
				{
					// Installed packages and a tool's hidden state (.git, .venv, .cargo) hold manifests of their own
					const auto sep = rest.find_first_of("/\\");
					const auto name = rest.substr(0, sep);
					if (name.starts_with('.') || iequals(name, "node_modules")) return skipped;
					++depth;
					rest = sep == npos ? std::string_view{} : rest.substr(sep + 1);
				}
				if (depth > _in.max_depth) return skipped;

				auto& f = _folders.emplace_back();
				f.path = folder;
				f.rel = rel;
				f.repo = best;
				f.depth = depth;
				return _folders.size() - 1;
			}

			// Whether a folder above f in its repository, nearest first, holds manifests that match
			template <typename F> bool any_ancestor(const folder_info& f, F&& match)
			{
				auto dir = f.path;
				for (auto d = f.depth; d > 0; --d)
				{
					dir = dir.parent();
					if (const auto it = _index.find(dir); it != _index.end() && it->second != skipped)
						if (match(_folders[it->second])) return true;
				}
				return false;
			}

			std::optional<project> detect_folder(folder_info& f)
			{
				project base;
				base.folder = as_file(f.path);
				base.name = f.path.name().sv();
				if (f.repo < _in.repository_names.size()) base.repository = _in.repository_names[f.repo];
				base.depth = f.depth;

				// The first kind with something to run wins; a repository's root keeps the first that applies at all,
				// so it still has a row to open a console from
				std::optional<project> fallback;
				for (const auto attempt :
				     {&detector::try_dd, &detector::try_just, &detector::try_make, &detector::try_cmake,
				      &detector::try_cargo, &detector::try_dotnet, &detector::try_node, &detector::try_python})
				{
					auto p = base;
					if (!(this->*attempt)(f, p)) continue;
					if (!p.run.empty() || !p.build.empty() || !p.test.empty()) return p;
					if (!fallback && f.depth == 0) fallback = std::move(p);
				}
				return fallback;
			}

			bool try_dd(folder_info& f, project& p)
			{
				const auto powershell = _in.sh == shell::powershell;
				if (powershell ? !f.dd_ps1 : !f.dd_sh) return false;
				const std::string_view script = powershell ? "& .\\dd.ps1" : "./dd";
				p.type = kind::dd;
				p.detail = "dd";
				p.run = std::format("{} run", script);
				p.build = std::format("{} build", script);
				p.test = std::format("{} test", script);
				return true;
			}

			bool try_just(folder_info& f, project& p)
			{
				if (f.justfile.is_empty()) return false;
				const auto text = read(f.justfile);
				p.type = kind::just;
				if (has_just_recipe(text, "run")) p.run = "just run";
				if (has_just_recipe(text, "build")) p.build = "just build";
				if (has_just_recipe(text, "test")) p.test = "just test";
				p.detail = describe(kind_name(kind::just), p);
				return true;
			}

			bool try_make(folder_info& f, project& p)
			{
				// One below another Makefile is its recursive make's, built with it
				if (f.makefile.is_empty() ||
				    any_ancestor(f, [](const folder_info& above) { return !above.makefile.is_empty(); }))
					return false;
				const auto t = read_make_targets(read(f.makefile));
				p.type = kind::make;
				if (t.run) p.run = "make run";
				if (t.build) p.build = "make build";
				else if (t.all && !t.all_first) p.build = "make all";
				else if (t.any) p.build = "make";
				if (t.test) p.test = "make test";
				else if (t.check) p.test = "make check";
				p.detail = describe(kind_name(kind::make), p);
				return true;
			}

			// Whether a folder is a CMake project of its own: it has presets, or a CMakeLists.txt that names a project
			bool is_cmake_root(folder_info& f)
			{
				if (!f.cmake_root)
				{
					auto name = f.cmake_lists.is_empty() ? std::nullopt : cmake_project_name(read(f.cmake_lists));
					f.cmake_root = f.cmake_presets || name.has_value();
					if (name) f.cmake_name = std::move(*name);
				}
				return *f.cmake_root;
			}

			bool try_cmake(folder_info& f, project& p)
			{
				// One below a CMake project is its add_subdirectory, built with it
				if (!is_cmake_root(f) || any_ancestor(f, [this](folder_info& above) { return is_cmake_root(above); }))
					return false;

				auto proj = cmake::discover_project(p.folder, _in.host);
				if (!f.cmake_name.empty())
				{
					p.name = f.cmake_name;
					proj.name = f.cmake_name;
				}
				p.type = kind::cmake;
				const auto* cfg = proj.default_configure_preset();
				if (!cfg)
				{
					p.detail = std::format("{} · no preset for {}", kind_name(kind::cmake), _in.host);
					return true;
				}

				const auto sh = _in.sh;
				const auto* build = proj.find_build_for(cfg->name);
				const auto tests = proj.test_presets_for(cfg->name);
				const auto* test = tests.empty() ? nullptr : tests.front();
				const core::folder_path binary_dir{cfg->binary_dir};
				const auto configured = exists(binary_dir.combine_file("CMakeCache.txt"));

				// Commands run in the project's folder, so a build folder inside it is named from there
				auto bin_text = std::string_view(cfg->binary_dir);
				if (const auto folder = f.path.text().sv();
				    bin_text.size() > folder.size() && core::folder_contains(folder, bin_text))
				{
					bin_text.remove_prefix(core::path_prefix_length(bin_text, folder));
					while (!bin_text.empty() && core::is_path_sep(bin_text.front())) bin_text.remove_prefix(1);
				}
				const auto bin = word(sh, bin_text);
				auto configuration = build ? build->configuration : std::string{};
				if (configuration.empty()) configuration = cfg->build_type;
				// Without a preset, a multi-config generator is told which configuration to build and test
				const auto config_flag = [&](const std::string_view flag)
				{
					return configuration.empty() ? std::string{} : std::format(" {} {}", flag, word(sh, configuration));
				};

				// A preset synthesized from a bare CMakeLists.txt has no presets file for --preset to read
				std::string configure;
				if (!configured && cfg->synthetic)
					configure = std::format("cmake -S . -B {} {}", bin,
					                        word(sh, "-DCMAKE_BUILD_TYPE=" + cfg->build_type));
				else if (!configured) configure = std::format("cmake --preset {}", word(sh, cfg->name));

				const auto build_step = build && !build->synthetic
				                            ? std::format("cmake --build --preset {}", word(sh, build->name))
				                            : std::format("cmake --build {}{}", bin, config_flag("--config"));
				const auto test_step = test && !test->synthetic
				                           ? std::format("ctest --preset {}", word(sh, test->name))
				                           : std::format("ctest --test-dir {}{}", bin, config_flag("-C"));

				proj.targets = cmake::read_file_api_targets(as_file(binary_dir), configuration);
				const auto* target = proj.default_run_target();
				std::string launch;
				if (target && !target->looks_like_test())
					launch = sh == shell::powershell ? std::format("& {}", quote(sh, target->artifact_path))
					                                 : quote(sh, target->artifact_path);
				else
					launch = std::format("{} {}", sh == shell::powershell ? "Write-Host" : "echo",
					                     quote(sh, "Built. The executable is not known until CMake has configured "
					                               "the project: Run again to launch it."));

				p.detail = std::format("{} · {}", kind_name(kind::cmake), cfg->label());
				p.build = chain(sh, {configure, build_step});
				p.test = chain(sh, {configure, build_step, test_step});
				p.run = chain(sh, {configure, build_step, launch});
				p.needs_msvc = iequals(_in.host, "Windows") && cfg->needs_msvc_env(_in.host);
				if (p.needs_msvc)
				{
					p.msvc_arch = cfg->effective_architecture();
					if (p.msvc_arch.empty()) p.msvc_arch = "x64";
				}
				return true;
			}

			const cargo_manifest& cargo_of(folder_info& f)
			{
				if (!f.cargo_info) f.cargo_info = read_cargo_manifest(read(f.cargo));
				return *f.cargo_info;
			}

			// A package below a [workspace] is one of its members unless the workspace excludes it
			bool in_cargo_workspace(const folder_info& f)
			{
				return any_ancestor(f, [&](folder_info& above)
				{
					if (above.cargo.is_empty() || !cargo_of(above).workspace) return false;
					auto rel = std::string(f.rel.substr(std::min(above.rel.size(), f.rel.size())));
					while (!rel.empty() && core::is_path_sep(rel.front())) rel.erase(0, 1);
					std::ranges::replace(rel, '\\', '/');
					return std::ranges::none_of(cargo_of(above).exclude, [&](const std::string& excluded)
					{ return rel == excluded || (rel.starts_with(excluded) && rel[excluded.size()] == '/'); });
				});
			}

			bool try_cargo(folder_info& f, project& p)
			{
				if (f.cargo.is_empty()) return false;
				const auto& m = cargo_of(f);
				if (!m.package && !m.workspace) return false;

				p.type = kind::cargo;
				const std::string_view whole = m.workspace ? " --workspace" : "";
				p.build = std::format("cargo build{}", whole);
				p.test = std::format("cargo test{}", whole);
				const std::string_view label = m.workspace ? "Cargo workspace" : "Cargo";
				if (!m.package)
				{
					p.detail = label;
					return true;
				}

				if (!m.name.empty()) p.name = m.name;
				// A [[bin]] at src/main.rs names the binary Cargo would otherwise find there by itself
				const auto main_named = std::ranges::any_of(m.bins, [&](const cargo_bin& b)
				{ return b.path == "src/main.rs" || (b.path.empty() && b.name == m.name); });
				const auto implicit_main = !main_named && exists(f.path.combine("src").combine_file("main.rs"));
				const auto binaries = m.bins.size() + (implicit_main ? 1 : 0);
				if (binaries == 0)
				{
					// A library in a workspace is built and tested with it
					if (in_cargo_workspace(f)) return false;
					p.detail = std::format("{} · library", label);
					return true;
				}
				// cargo run asks which binary to run when there are several and none is the default
				p.run = binaries == 1 || !m.default_run.empty()
				            ? std::string("cargo run")
				            : std::format("cargo run --bin {}",
				                          word(_in.sh, implicit_main ? m.name : m.bins.front().name));
				p.detail = std::format("{} · binary", label);
				return true;
			}

			bool try_dotnet(folder_info& f, project& p)
			{
				if (f.solutions.empty() && f.dotnet_projects.empty()) return false;

				const core::file_path* exe = nullptr;
				const core::file_path* tests = nullptr;
				std::string_view exe_type;
				for (const auto& path : f.dotnet_projects)
				{
					const auto text = read(path);
					if (is_test_project(text, path.file_name_without_extension()))
					{
						if (!tests) tests = &path;
					}
					else if (const auto type = runnable_output(text); !type.empty() && !exe)
					{
						exe = &path;
						exe_type = type;
					}
				}

				const auto sh = _in.sh;
				const auto file = [sh](const core::file_path& path)
				{
					return quote(sh, path.name().sv());
				};
				if (exe) p.run = std::format("dotnet run --project {}", file(*exe));
				if (!f.solutions.empty())
				{
					// The solution builds and tests everything in it; a runnable project beside it gives Run
					const auto& solution = f.solutions.front();
					p.name = solution.file_name_without_extension();
					p.build = std::format("dotnet build {}", file(solution));
					p.test = std::format("dotnet test {}", file(solution));
					p.detail = ".NET · solution";
				}
				else if (exe || tests)
				{
					const auto& primary = exe ? *exe : *tests;
					p.name = primary.file_name_without_extension();
					p.build = std::format("dotnet build {}", file(primary));
					if (tests) p.test = std::format("dotnet test {}", file(*tests));
					p.detail = exe ? std::format(".NET · {}", exe_type) : std::string(".NET · tests");
				}
				else if (f.depth == 0 && f.manifests == 1)
				{
					// A library is listed only where it is all a repository holds at its root
					const auto& library = f.dotnet_projects.front();
					p.name = library.file_name_without_extension();
					p.build = std::format("dotnet build {}", file(library));
					p.detail = ".NET · library";
				}
				else
				{
					return false;
				}
				p.type = kind::dotnet;
				return true;
			}

			std::string_view lockfile_manager(const core::folder_path& dir) const
			{
				if (exists(dir.combine_file("pnpm-lock.yaml"))) return "pnpm";
				if (exists(dir.combine_file("yarn.lock"))) return "yarn";
				if (exists(dir.combine_file("bun.lockb")) || exists(dir.combine_file("bun.lock"))) return "bun";
				if (exists(dir.combine_file("package-lock.json"))) return "npm";
				return {};
			}

			// The lockfile beside it names the tool that installs it; packageManager names it before there is one, and
			// a workspace's lockfile is at its root
			std::string_view package_manager(const folder_info& f, const json::value& package)
			{
				if (const auto beside = lockfile_manager(f.path); !beside.empty()) return beside;
				const auto declared = package["packageManager"].text();
				for (const std::string_view manager : {"pnpm", "yarn", "bun", "npm"})
					if (declared.starts_with(manager) && declared.substr(manager.size()).starts_with('@'))
						return manager;
				auto dir = f.path;
				for (auto d = f.depth; d > 0; --d)
				{
					dir = dir.parent();
					if (const auto above = lockfile_manager(dir); !above.empty()) return above;
				}
				return "npm";
			}

			bool try_node(folder_info& f, project& p)
			{
				if (f.package_json.is_empty()) return false;
				const auto text = read(f.package_json);
				const auto parsed = json::parse(strip_bom(text));
				if (!parsed || !parsed.root.is_object()) return false;

				const auto& package = parsed.root;
				if (const auto name = package["name"].text(); !name.empty()) p.name = name;
				const auto manager = package_manager(f, package);
				const auto& scripts = package["scripts"];
				const auto has = [&](const std::string_view script)
				{
					return !scripts[script].text().empty();
				};

				p.type = kind::node;
				p.detail = std::format("{} · {}", kind_name(kind::node), manager);
				if (has("dev")) p.run = script_command(manager, "dev");
				else if (has("start")) p.run = script_command(manager, "start");
				if (has("build")) p.build = script_command(manager, "build");
				// npm init writes a test script that only fails
				if (has("test") && !scripts["test"].text().contains("no test specified"))
					p.test = script_command(manager, "test");
				return true;
			}

			bool try_python(folder_info& f, project& p)
			{
				if (f.pyproject.is_empty() && f.setup_py.is_empty()) return false;

				std::string name;
				auto pytest = false;
				if (!f.pyproject.is_empty())
				{
					const auto text = read(f.pyproject);
					name = python_project_name(text);
					pytest = icontains(text, "pytest");
				}
				if (name.empty() && !f.setup_py.is_empty()) name = setup_py_name(read(f.setup_py));
				if (!name.empty()) p.name = name;

				p.type = kind::python;
				p.detail = kind_name(kind::python);
				// A distribution's module is its name as written, or that in lower case
				const auto module = module_of(p.name);
				auto lower = core::to_lower(module);
				if (lower == module) lower.clear();
				for (const auto& candidate : {module, lower})
				{
					if (candidate.empty()) continue;
					if (exists(f.path.combine(candidate).combine_file("__main__.py")) ||
					    exists(f.path.combine("src").combine(candidate).combine_file("__main__.py")))
					{
						p.run = std::format("python -m {}", candidate);
						p.detail = std::format("{} · module", kind_name(kind::python));
						break;
					}
				}
				for (const std::string_view script : {"main.py", "app.py"})
				{
					if (!p.run.empty()) break;
					if (exists(f.path.combine_file(script)))
					{
						p.run = std::format("python {}", script);
						p.detail = std::format("{} · {}", kind_name(kind::python), script);
					}
				}
				if (pytest || exists(as_file(f.path.combine("tests")))) p.test = "python -m pytest";
				return true;
			}
		};
	}

	std::string_view kind_name(const kind k)
	{
		switch (k)
		{
		case kind::dd: return "dd";
		case kind::just: return "just";
		case kind::make: return "make";
		case kind::cmake: return "CMake";
		case kind::cargo: return "Cargo";
		case kind::dotnet: return ".NET";
		case kind::node: return "Node";
		case kind::python: return "Python";
		}
		return {};
	}

	bool is_manifest_name(const std::string_view file_name)
	{
		return manifest_of(file_name) != manifest::none;
	}

	std::vector<project> detect(const detect_input& in, const read_text& read, const file_exists& exists)
	{
		return detector(in, read, exists).detect();
	}

	std::string msvc_prefix(const core::file_path& vs_install, const std::string_view arch)
	{
		auto vs = vs_install.str();
		while (vs.size() > 3 && (vs.back() == '\\' || vs.back() == '/')) vs.pop_back();
		// Visual Studio's paths are Windows', whatever the separator of the host that writes them
		return std::format("Import-Module {}; Enter-VsDevShell -VsInstallPath {} -SkipAutomaticLocation "
		                   "-DevCmdArguments {}; ",
		                   powershell_quote(vs + "\\Common7\\Tools\\Microsoft.VisualStudio.DevShell.dll"),
		                   powershell_quote(vs),
		                   powershell_quote(std::format("-arch={} -host_arch=x64", arch.empty() ? "x64" : arch)));
	}

	std::string powershell_quote(const std::string_view text)
	{
		std::string out;
		out.reserve(text.size() + 2);
		out += '\'';
		for (size_t i = 0; i < text.size(); ++i)
		{
			// PowerShell also ends a single-quoted string at a typographic one, U+2018 to U+201B
			if (static_cast<uint8_t>(text[i]) == 0xE2 && i + 2 < text.size() &&
			    static_cast<uint8_t>(text[i + 1]) == 0x80 && static_cast<uint8_t>(text[i + 2]) >= 0x98 &&
			    static_cast<uint8_t>(text[i + 2]) <= 0x9B)
			{
				out.append(text.substr(i, 3));
				out.append(text.substr(i, 3));
				i += 2;
				continue;
			}
			out += text[i];
			if (text[i] == '\'') out += '\'';
		}
		out += '\'';
		return out;
	}

	std::string sh_quote(const std::string_view text)
	{
		std::string out;
		out.reserve(text.size() + 2);
		out += '\'';
		for (const auto c : text)
		{
			if (c == '\'') out += "'\\''";
			else out += c;
		}
		out += '\'';
		return out;
	}
}
