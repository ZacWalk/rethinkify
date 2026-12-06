// cmake_project.cpp — Pure CMake Presets evaluator, File API codemodel reader, CTest JSON parser,
// compile_commands include-path extractor, MSVC environment probe and debugger detection.

#include "pch.h"
#include "cmake_project.h"
#include "json.h"

namespace cmake
{
	namespace
	{
		std::string read_env(const std::string_view name)
		{
			if (name.empty()) return {};
			const std::string key(name);
#ifdef _MSC_VER
			char* raw = nullptr;
			size_t len = 0;
			if (_dupenv_s(&raw, &len, key.c_str()) != 0 || !raw) return {};
			std::string result(raw);
			std::free(raw);
			return result;
#else
			const auto* value = std::getenv(key.c_str());
			return value ? std::string(value) : std::string{};
#endif
		}

		// A compile command's arguments as a shell would split them: quoted runs kept whole, \" and \\ in double quotes
		std::vector<std::string> split_arguments(const std::string_view text)
		{
			std::vector<std::string> args;
			std::string current;
			bool in_token = false;
			char quote = 0;
			for (size_t i = 0; i < text.size(); ++i)
			{
				const char c = text[i];
				if (quote != 0)
				{
					if (c == '\\' && quote == '"' && i + 1 < text.size() && (text[i + 1] == '"' || text[i + 1] == '\\'))
						current += text[++i];
					else if (c == quote) quote = 0;
					else current += c;
					continue;
				}
				if (c == '"' || c == '\'')
				{
					quote = c;
					in_token = true;
				}
				else if (c == ' ' || c == '\t' || c == '\r' || c == '\n')
				{
					if (in_token)
					{
						args.push_back(std::move(current));
						current.clear();
						in_token = false;
					}
				}
				else
				{
					current += c;
					in_token = true;
				}
			}
			if (in_token) args.push_back(std::move(current));
			return args;
		}

		std::string read_whole_file(const core::file_path& path)
		{
			const auto handle = platform::open_file(path, platform::file_open_mode::read);
			if (!handle) return {};
			const auto size = handle->size();
			if (size == 0 || size > 32u * 1024u * 1024u) return {};
			std::string out(static_cast<size_t>(size), '\0');
			const auto got = handle->read(reinterpret_cast<uint8_t*>(out.data()), static_cast<uint32_t>(size));
			out.resize(got);
			return out;
		}

		bool is_multi_config_generator(const std::string_view gen)
		{
			return core::ifind(gen, "Visual Studio") != std::string_view::npos ||
			       core::ifind(gen, "Multi-Config") != std::string_view::npos ||
			       core::ifind(gen, "Xcode") != std::string_view::npos;
		}

		std::string normalize_path(std::string s)
		{
			if (core::windows_path_semantics) std::ranges::replace(s, '/', '\\');
			else std::ranges::replace(s, '\\', '/');
			while (s.size() > 3 && (s.back() == '\\' || s.back() == '/')) s.pop_back();
			return s;
		}

		std::string resolve_relative_dir(const core::file_path& base, const std::string_view rel)
		{
			if (rel.empty()) return {};
			if (core::is_path(rel) || (rel.size() > 2 && rel[1] == ':') || rel.starts_with('/') ||
			    rel.starts_with("\\\\"))
				return normalize_path(std::string(rel));
			auto combined = base.str();
			if (!combined.empty() && !core::is_path_sep(combined.back()))
				combined += core::windows_path_semantics ? '\\' : '/';
			combined.append(rel);
			return normalize_path(std::move(combined));
		}

		struct macro_context
		{
			std::string source_dir;
			std::string source_parent_dir;
			std::string source_dir_name;
			std::string file_dir;
			std::string preset_name;
			std::string host;
		};

		std::string expand_macros(const std::string_view text, const macro_context& ctx)
		{
			std::string out;
			out.reserve(text.size());
			size_t i = 0;
			while (i < text.size())
			{
				if (text[i] == '$')
				{
					if (i + 1 < text.size() && text[i + 1] == '{')
					{
						if (const auto close = text.find('}', i + 2); close != std::string_view::npos)
						{
							const auto var = text.substr(i + 2, close - (i + 2));
							if (var == "sourceDir") out += ctx.source_dir;
							else if (var == "sourceParentDir") out += ctx.source_parent_dir;
							else if (var == "sourceDirName") out += ctx.source_dir_name;
							else if (var == "fileDir") out += ctx.file_dir;
							else if (var == "presetName") out += ctx.preset_name;
							else if (var == "hostSystemName") out += ctx.host;
							else if (var == "pathListSep") out += core::windows_path_semantics ? ';' : ':';
							else if (var == "dollar") out += '$';
							else out.append(text.substr(i, close - i + 1));
							i = close + 1;
							continue;
						}
					}
					else if ((text.substr(i).starts_with("$env{") || text.substr(i).starts_with("$penv{")))
					{
						const auto open = text.find('{', i);
						if (const auto close = text.find('}', open + 1); close != std::string_view::npos)
						{
							out += read_env(text.substr(open + 1, close - (open + 1)));
							i = close + 1;
							continue;
						}
					}
				}
				out += text[i++];
			}
			return out;
		}

		// Evaluates a CMakePresets.json condition object against the host macro context
		bool evaluate_condition(const json::value& cond, const macro_context& ctx, const int depth = 0)
		{
			if (depth > 16 || cond.is_null()) return true;
			if (!cond.is_object()) return true;
			const auto type = cond["type"].text();
			if (type == "const") return cond["value"].boolean(true);
			if (type == "equals" || type == "notEquals")
			{
				const auto lhs = expand_macros(cond["lhs"].text(), ctx);
				const auto rhs = expand_macros(cond["rhs"].text(), ctx);
				const auto eq = lhs == rhs;
				return type == "equals" ? eq : !eq;
			}
			if (type == "inList" || type == "notInList")
			{
				const auto needle = expand_macros(cond["string"].text(), ctx);
				bool found = false;
				for (const auto& item : cond["list"].items())
					if (expand_macros(item.text(), ctx) == needle) found = true;
				return type == "inList" ? found : !found;
			}
			if (type == "matches" || type == "notMatches")
			{
				const auto text = expand_macros(cond["string"].text(), ctx);
				const auto pat = expand_macros(cond["regex"].text(), ctx);
				const auto matched = !pat.empty() && text.contains(pat);
				return type == "matches" ? matched : !matched;
			}
			if (type == "anyOf")
			{
				for (const auto& c : cond["conditions"].items())
					if (evaluate_condition(c, ctx, depth + 1)) return true;
				return false;
			}
			if (type == "allOf")
			{
				for (const auto& c : cond["conditions"].items())
					if (!evaluate_condition(c, ctx, depth + 1)) return false;
				return true;
			}
			if (type == "not") return !evaluate_condition(cond["condition"], ctx, depth + 1);
			return true;
		}

		// Visual Studio vendor metadata often marks Windows-only presets when no explicit condition is written
		bool vendor_allows_host(const json::value& preset, const std::string_view host)
		{
			const auto& vs = preset["vendor"]["microsoft.com/VisualStudioSettings/CMake/1.0"];
			if (!vs.is_object()) return true;
			const auto& os_list = vs["hostOS"];
			if (!os_list.is_array() || os_list.items().empty()) return true;
			for (const auto& entry : os_list.items())
			{
				const auto os = entry.text();
				if (core::icmp(os, host) == 0) return true;
				if (core::icmp(host, "Darwin") == 0 && (core::icmp(os, "macOS") == 0 || core::icmp(os, "OSX") == 0))
					return true;
			}
			return false;
		}

		std::vector<std::string> inherits_list(const json::value& obj)
		{
			std::vector<std::string> out;
			const auto& inh = obj["inherits"];
			if (inh.is_array())
			{
				for (const auto& item : inh.items())
					if (const auto s = item.text(); !s.empty()) out.emplace_back(s);
			}
			else if (const auto s = inh.text(); !s.empty())
			{
				out.emplace_back(s);
			}
			return out;
		}

		std::string cache_var_text(const json::value& cache_vars, const std::string_view key)
		{
			if (!cache_vars.is_object() || !cache_vars.contains(key)) return {};
			const auto& v = cache_vars[key];
			if (v.is_object()) return std::string(v["value"].text());
			return std::string(v.text());
		}

		struct raw_preset_entry
		{
			json::value obj;
			std::string file_dir;
		};

		void collect_raw_array(const json::value& arr, const std::string& file_dir, std::vector<std::string>& order,
		                       std::unordered_map<std::string, raw_preset_entry, core::hash, core::eq>& map)
		{
			if (!arr.is_array()) return;
			for (const auto& item : arr.items())
			{
				const auto name = item["name"].text();
				if (name.empty()) continue;
				const std::string key(name);
				if (!map.contains(key)) order.push_back(key);
				map[key] = {item, file_dir};
			}
		}

		void load_presets_tree(const core::file_path& file, const std::string_view inline_text,
		                       std::vector<std::string>& cfg_order,
		                       std::unordered_map<std::string, raw_preset_entry, core::hash, core::eq>& cfg_map,
		                       std::vector<std::string>& bld_order,
		                       std::unordered_map<std::string, raw_preset_entry, core::hash, core::eq>& bld_map,
		                       std::vector<std::string>& tst_order,
		                       std::unordered_map<std::string, raw_preset_entry, core::hash, core::eq>& tst_map,
		                       std::set<std::string, core::iless>& visited, const int depth)
		{
			if (depth > 8) return;
			const auto key = file.str();
			if (!key.empty())
			{
				if (visited.contains(key)) return;
				visited.insert(key);
			}
			const auto text = inline_text.empty() ? read_whole_file(file) : std::string(inline_text);
			if (text.empty()) return;
			const auto parsed = json::parse(text);
			if (!parsed || !parsed.root.is_object()) return;

			const auto file_dir = file.is_empty() ? std::string{} : file.folder().text().str();

			// Includes are loaded first so local presets can inherit from or override them
			if (const auto& inc = parsed.root["include"]; inc.is_array())
			{
				for (const auto& item : inc.items())
				{
					const auto rel = item.text();
					if (rel.empty()) continue;
					const auto inc_path = core::file_path{resolve_relative_dir(core::file_path{file_dir}, rel)};
					load_presets_tree(inc_path, {}, cfg_order, cfg_map, bld_order, bld_map, tst_order, tst_map, visited,
					                  depth + 1);
				}
			}

			collect_raw_array(parsed.root["configurePresets"], file_dir, cfg_order, cfg_map);
			collect_raw_array(parsed.root["buildPresets"], file_dir, bld_order, bld_map);
			collect_raw_array(parsed.root["testPresets"], file_dir, tst_order, tst_map);
		}

		// Builds an inheritance chain in child-first order (closest overrides first), guarding cycles
		void gather_chain(const std::string& name,
		                  const std::unordered_map<std::string, raw_preset_entry, core::hash, core::eq>& map,
		                  std::vector<const raw_preset_entry*>& chain, std::set<std::string>& seen)
		{
			if (seen.contains(name)) return;
			const auto it = map.find(name);
			if (it == map.end()) return;
			seen.insert(name);
			chain.push_back(&it->second);
			for (const auto& parent : inherits_list(it->second.obj)) gather_chain(parent, map, chain, seen);
		}

		bool chain_matches_host(const std::vector<const raw_preset_entry*>& chain, const macro_context& ctx)
		{
			bool any_explicit_condition = false;
			for (const auto* entry : chain)
			{
				if (entry->obj.contains("condition") && !entry->obj["condition"].is_null())
				{
					any_explicit_condition = true;
					if (!evaluate_condition(entry->obj["condition"], ctx)) return false;
				}
			}
			if (!any_explicit_condition)
			{
				for (const auto* entry : chain)
					if (!vendor_allows_host(entry->obj, ctx.host)) return false;
			}
			return true;
		}

		std::string first_text(const std::vector<const raw_preset_entry*>& chain, const std::string_view key)
		{
			for (const auto* entry : chain)
				if (const auto t = entry->obj[key].text(); !t.empty()) return std::string(t);
			return {};
		}

		std::string first_cache_var(const std::vector<const raw_preset_entry*>& chain, const std::string_view key)
		{
			for (const auto* entry : chain)
				if (const auto t = cache_var_text(entry->obj["cacheVariables"], key); !t.empty()) return t;
			return {};
		}

		std::string first_architecture(const std::vector<const raw_preset_entry*>& chain)
		{
			for (const auto* entry : chain)
			{
				const auto& arch = entry->obj["architecture"];
				if (arch.is_object())
				{
					if (const auto v = arch["value"].text(); !v.empty()) return std::string(v);
				}
				else if (const auto v = arch.text(); !v.empty())
				{
					return std::string(v);
				}
			}
			return {};
		}

		project build_project_from_raw(
			const core::file_path& root, const std::string_view host, const bool has_presets, const bool has_cmakelists,
			const std::vector<std::string>& cfg_order,
			const std::unordered_map<std::string, raw_preset_entry, core::hash, core::eq>& cfg_map,
			const std::vector<std::string>& bld_order,
			const std::unordered_map<std::string, raw_preset_entry, core::hash, core::eq>& bld_map,
			const std::vector<std::string>& tst_order,
			const std::unordered_map<std::string, raw_preset_entry, core::hash, core::eq>& tst_map)
		{
			project result;
			result.root = root;
			result.name = std::string(root.name().sv());
			result.has_presets = has_presets;
			result.has_cmakelists = has_cmakelists;
			result.valid = has_presets || has_cmakelists;

			macro_context base_ctx;
			base_ctx.source_dir = root.str();
			base_ctx.source_parent_dir = root.folder().text().str();
			base_ctx.source_dir_name = std::string(root.name().sv());
			base_ctx.file_dir = root.str();
			base_ctx.host = std::string(host);

			std::set<std::string> visible_cfg_names;
			for (const auto& name : cfg_order)
			{
				const auto& entry = cfg_map.at(name);
				if (entry.obj["hidden"].boolean(false)) continue;

				std::vector<const raw_preset_entry*> chain;
				std::set<std::string> seen;
				gather_chain(name, cfg_map, chain, seen);

				auto ctx = base_ctx;
				ctx.preset_name = name;
				ctx.file_dir = entry.file_dir.empty() ? root.str() : entry.file_dir;
				if (!chain_matches_host(chain, ctx)) continue;

				configure_preset p;
				p.name = name;
				p.display_name = std::string(entry.obj["displayName"].text());
				p.description = std::string(entry.obj["description"].text());
				p.generator = expand_macros(first_text(chain, "generator"), ctx);
				auto raw_bin = first_text(chain, "binaryDir");
				if (raw_bin.empty()) raw_bin = "${sourceDir}/build/${presetName}";
				p.binary_dir = resolve_relative_dir(root, expand_macros(raw_bin, ctx));
				p.architecture = expand_macros(first_architecture(chain), ctx);
				p.build_type = expand_macros(first_cache_var(chain, "CMAKE_BUILD_TYPE"), ctx);
				p.c_compiler = expand_macros(first_cache_var(chain, "CMAKE_C_COMPILER"), ctx);
				p.cxx_compiler = expand_macros(first_cache_var(chain, "CMAKE_CXX_COMPILER"), ctx);
				p.multi_config = is_multi_config_generator(p.generator);
				visible_cfg_names.insert(p.name);
				result.configure_presets.push_back(std::move(p));
			}

			for (const auto& name : bld_order)
			{
				const auto& entry = bld_map.at(name);
				if (entry.obj["hidden"].boolean(false)) continue;

				std::vector<const raw_preset_entry*> chain;
				std::set<std::string> seen;
				gather_chain(name, bld_map, chain, seen);

				auto ctx = base_ctx;
				ctx.preset_name = name;
				ctx.file_dir = entry.file_dir.empty() ? root.str() : entry.file_dir;
				if (!chain_matches_host(chain, ctx)) continue;

				build_preset p;
				p.name = name;
				p.display_name = std::string(entry.obj["displayName"].text());
				p.configure_preset = first_text(chain, "configurePreset");
				if (p.configure_preset.empty() || !visible_cfg_names.contains(p.configure_preset)) continue;
				p.configuration = first_text(chain, "configuration");
				for (const auto* item : chain)
				{
					const auto& targets = item->obj["targets"];
					if (targets.is_array())
					{
						for (const auto& t : targets.items())
							if (const auto s = t.text(); !s.empty()) p.targets.emplace_back(s);
						break;
					}
					if (const auto s = targets.text(); !s.empty())
					{
						p.targets.emplace_back(s);
						break;
					}
				}
				result.build_presets.push_back(std::move(p));
			}

			for (const auto& name : tst_order)
			{
				const auto& entry = tst_map.at(name);
				if (entry.obj["hidden"].boolean(false)) continue;

				std::vector<const raw_preset_entry*> chain;
				std::set<std::string> seen;
				gather_chain(name, tst_map, chain, seen);

				auto ctx = base_ctx;
				ctx.preset_name = name;
				ctx.file_dir = entry.file_dir.empty() ? root.str() : entry.file_dir;
				if (!chain_matches_host(chain, ctx)) continue;

				test_preset p;
				p.name = name;
				p.display_name = std::string(entry.obj["displayName"].text());
				p.configure_preset = first_text(chain, "configurePreset");
				if (p.configure_preset.empty() || !visible_cfg_names.contains(p.configure_preset)) continue;
				p.configuration = first_text(chain, "configuration");
				result.test_presets.push_back(std::move(p));
			}

			// External CMake project without CMakePresets.json: synthesize Debug and Release presets
			if (!has_presets && has_cmakelists)
			{
				for (const auto& [name, display, build_type] :
				     {std::tuple{"debug", "Debug", "Debug"}, std::tuple{"release", "Release", "Release"}})
				{
					configure_preset c;
					c.name = name;
					c.display_name = display;
					c.build_type = build_type;
					c.binary_dir = resolve_relative_dir(root, std::format("build/{}", name));
					c.synthetic = true;
					result.configure_presets.push_back(c);

					build_preset b;
					b.name = name;
					b.display_name = display;
					b.configure_preset = name;
					b.configuration = build_type;
					b.synthetic = true;
					result.build_presets.push_back(b);

					test_preset t;
					t.name = name;
					t.display_name = display;
					t.configure_preset = name;
					t.configuration = build_type;
					t.synthetic = true;
					result.test_presets.push_back(t);
				}
			}

			return result;
		}

		std::string run_process_capture(const core::file_path& exe, std::vector<std::string> args,
		                                const core::file_path& cwd, std::string& stderr_out)
		{
			platform::process_options opts;
			opts.exe = exe.str();
			opts.args = std::move(args);
			opts.cwd = cwd.str();
			const auto proc = platform::process_spawn(opts);
			if (!proc) return {};
			platform::process_close_input(proc);

			std::string out;
			char buf[8192];
			while (const auto n = platform::process_read(proc, buf, sizeof(buf))) out.append(buf, n);
			while (const auto n = platform::process_read_err(proc, buf, sizeof(buf))) stderr_out.append(buf, n);
			return out;
		}

		core::file_path find_in_path_list(const std::string_view name, const std::string_view path_list)
		{
			if (name.empty() || path_list.empty()) return {};
			const auto sep = core::windows_path_semantics ? ';' : ':';
			const auto exe_name = platform::executable_file_name(name);
			const std::string_view lookup = exe_name.empty() ? name : std::string_view(exe_name);
			size_t pos = 0;
			while (pos < path_list.size())
			{
				const auto end = path_list.find(sep, pos);
				const auto dir = path_list.substr(pos, end == std::string_view::npos ? end : end - pos);
				if (!dir.empty())
				{
					const auto candidate = core::folder_path{dir}.combine_file(lookup);
					if (platform::exists(candidate) && !platform::is_directory(candidate)) return candidate;
				}
				if (end == std::string_view::npos) break;
				pos = end + 1;
			}
			return {};
		}

		bool is_cmake_internal_target(const std::string_view name)
		{
			static constexpr std::string_view internal[] = {
				"ALL_BUILD",
				"ZERO_CHECK",
				"INSTALL",
				"PACKAGE",
				"RUN_TESTS",
				"Continuous",
				"ContinuousBuild",
				"ContinuousConfigure",
				"ContinuousCoverage",
				"ContinuousMemCheck",
				"ContinuousStart",
				"ContinuousSubmit",
				"ContinuousTest",
				"ContinuousUpdate",
				"Experimental",
				"ExperimentalBuild",
				"ExperimentalConfigure",
				"ExperimentalCoverage",
				"ExperimentalMemCheck",
				"ExperimentalStart",
				"ExperimentalSubmit",
				"ExperimentalTest",
				"ExperimentalUpdate",
				"Nightly",
				"NightlyBuild",
				"NightlyConfigure",
				"NightlyCoverage",
				"NightlyMemCheck",
				"NightlyMemoryCheck",
				"NightlyStart",
				"NightlySubmit",
				"NightlyTest",
				"NightlyUpdate",
			};
			for (const auto s : internal)
				if (name == s) return true;
			return name.ends_with("-populate");
		}
	}

	std::string_view host_system_name()
	{
#ifdef _WIN32
		return "Windows";
#elif defined(__APPLE__)
		return "Darwin";
#else
		return "Linux";
#endif
	}

	std::string_view host_architecture()
	{
#if defined(_M_ARM64) || defined(__aarch64__)
		return "arm64";
#elif defined(_M_IX86) || defined(__i386__)
		return "x86";
#else
		return "x64";
#endif
	}

	bool configure_preset::is_debug() const
	{
		if (core::icmp(build_type, "Debug") == 0) return true;
		if (!build_type.empty()) return false;
		return core::ifind(name, "debug") != std::string_view::npos;
	}

	bool configure_preset::needs_msvc_env(const std::string_view host) const
	{
		const auto effective = host.empty() ? host_system_name() : host;
		if (core::icmp(effective, "Windows") != 0) return false;
		if (multi_config) return false;
		// Explicit gcc / g++ / mingw presets manage their own toolchain
		const auto comp = !cxx_compiler.empty() ? cxx_compiler : c_compiler;
		if (!comp.empty())
		{
			if (core::ifind(comp, "gcc") != std::string_view::npos ||
			    core::ifind(comp, "g++") != std::string_view::npos ||
			    core::ifind(comp, "mingw") != std::string_view::npos)
				return false;
		}
		return true;
	}

	std::string configure_preset::effective_architecture() const
	{
		if (!architecture.empty()) return core::to_lower(architecture);
		return std::string(host_architecture());
	}

	bool target_info::looks_like_test() const
	{
		return core::ifind(name, "test") != std::string_view::npos ||
		       core::ifind(name, "smoke") != std::string_view::npos ||
		       core::ifind(name, "bench") != std::string_view::npos;
	}

	const configure_preset* project::find_configure(const std::string_view preset_name) const
	{
		const auto it = std::ranges::find(configure_presets, preset_name, &configure_preset::name);
		return it == configure_presets.end() ? nullptr : &*it;
	}

	const build_preset* project::find_build_for(const std::string_view configure_name,
	                                            const std::string_view preferred_build) const
	{
		if (!preferred_build.empty())
		{
			const auto it = std::ranges::find(build_presets, preferred_build, &build_preset::name);
			if (it != build_presets.end() && it->configure_preset == configure_name) return &*it;
		}
		// Prefer exact name match, else first build preset referencing this configure preset
		for (const auto& b : build_presets)
			if (b.configure_preset == configure_name && b.name == configure_name) return &b;
		for (const auto& b : build_presets)
			if (b.configure_preset == configure_name) return &b;
		return nullptr;
	}

	std::vector<const test_preset*> project::test_presets_for(const std::string_view configure_name) const
	{
		std::vector<const test_preset*> out;
		for (const auto& t : test_presets)
			if (t.configure_preset == configure_name) out.push_back(&t);
		return out;
	}

	const configure_preset* project::default_configure_preset() const
	{
		if (configure_presets.empty()) return nullptr;
		// Prefer a single-config Debug preset matching the host architecture
		for (const auto& p : configure_presets)
			if (!p.multi_config && p.is_debug() && p.effective_architecture() == host_architecture()) return &p;
		for (const auto& p : configure_presets)
			if (!p.multi_config && p.is_debug()) return &p;
		for (const auto& p : configure_presets)
			if (p.is_debug()) return &p;
		return &configure_presets.front();
	}

	std::vector<const target_info*> project::runnable_targets() const
	{
		std::vector<const target_info*> out;
		for (const auto& t : targets)
			if (t.is_runnable() && !t.from_dependency) out.push_back(&t);
		if (out.empty())
		{
			for (const auto& t : targets)
				if (t.is_runnable()) out.push_back(&t);
		}
		return out;
	}

	const target_info* project::default_run_target(const std::string_view preferred) const
	{
		const auto runnables = runnable_targets();
		if (runnables.empty()) return nullptr;
		if (!preferred.empty())
		{
			for (const auto* t : runnables)
				if (t->name == preferred) return t;
		}
		// Prefer a non-test executable matching the project name, else first non-test executable
		for (const auto* t : runnables)
			if (!t->looks_like_test() && core::icmp(t->name, name) == 0) return t;
		for (const auto* t : runnables)
			if (!t->looks_like_test()) return t;
		return runnables.front();
	}

	bool is_cmake_project(const core::file_path& folder)
	{
		if (folder.is_empty()) return false;
		const core::folder_path f{folder.str()};
		return platform::exists(f.combine_file("CMakePresets.json")) ||
		       platform::exists(f.combine_file("CMakeUserPresets.json")) ||
		       platform::exists(f.combine_file("CMakeLists.txt"));
	}

	project discover_project(const core::file_path& root, const std::string_view host)
	{
		if (root.is_empty()) return {};
		const core::folder_path folder{root.str()};
		const auto presets_path = folder.combine_file("CMakePresets.json");
		const auto user_path = folder.combine_file("CMakeUserPresets.json");
		const auto lists_path = folder.combine_file("CMakeLists.txt");
		const auto has_presets = platform::exists(presets_path) || platform::exists(user_path);
		const auto has_lists = platform::exists(lists_path);
		if (!has_presets && !has_lists) return {};

		std::vector<std::string> cfg_order, bld_order, tst_order;
		std::unordered_map<std::string, raw_preset_entry, core::hash, core::eq> cfg_map, bld_map, tst_map;
		std::set<std::string, core::iless> visited;

		if (platform::exists(presets_path))
			load_presets_tree(presets_path, {}, cfg_order, cfg_map, bld_order, bld_map, tst_order, tst_map, visited, 0);
		if (platform::exists(user_path))
			load_presets_tree(user_path, {}, cfg_order, cfg_map, bld_order, bld_map, tst_order, tst_map, visited, 0);

		return build_project_from_raw(root, host, has_presets, has_lists, cfg_order, cfg_map, bld_order, bld_map,
		                              tst_order, tst_map);
	}

	project parse_presets_json(const core::file_path& root, const std::string_view presets_json,
	                           const std::string_view user_presets_json, const std::string_view host)
	{
		std::vector<std::string> cfg_order, bld_order, tst_order;
		std::unordered_map<std::string, raw_preset_entry, core::hash, core::eq> cfg_map, bld_map, tst_map;
		std::set<std::string, core::iless> visited;

		const auto has_presets = !presets_json.empty() || !user_presets_json.empty();
		if (!presets_json.empty())
			load_presets_tree(core::folder_path{root.str()}.combine_file("CMakePresets.json"), presets_json, cfg_order,
			                  cfg_map, bld_order, bld_map, tst_order, tst_map, visited, 0);
		if (!user_presets_json.empty())
			load_presets_tree(core::folder_path{root.str()}.combine_file("CMakeUserPresets.json"), user_presets_json,
			                  cfg_order, cfg_map, bld_order, bld_map, tst_order, tst_map, visited, 0);

		return build_project_from_raw(root, host, has_presets, !has_presets, cfg_order, cfg_map, bld_order, bld_map,
		                              tst_order, tst_map);
	}

	bool ensure_file_api_query(const core::file_path& binary_dir)
	{
		if (binary_dir.is_empty()) return false;
		auto dir = core::folder_path{binary_dir.str()};
		for (const auto part : {".cmake", "api", "v1", "query"})
		{
			dir = dir.combine(part);
			if (!platform::is_directory(core::file_path{dir}) && !platform::create_folder(dir)) return false;
		}
		const auto query = dir.combine_file("codemodel-v2");
		if (platform::exists(query)) return true;
		const auto handle = platform::open_file(query, platform::file_open_mode::create);
		return static_cast<bool>(handle);
	}

	std::vector<target_info> read_file_api_targets(const core::file_path& binary_dir,
	                                               const std::string_view config_filter)
	{
		std::vector<target_info> result;
		if (binary_dir.is_empty()) return result;
		const auto reply_dir =
			core::folder_path{binary_dir.str()}.combine(".cmake").combine("api").combine("v1").combine("reply");
		if (!platform::is_directory(core::file_path{reply_dir})) return result;

		// Newest index-*.json wins (lexicographically greatest filename per CMake File API spec)
		std::string newest_index;
		for (const auto& f : platform::iterate_file_items(reply_dir, false).files)
		{
			const auto name = f.name.sv();
			if (name.starts_with("index-") && name.ends_with(".json") && name > newest_index) newest_index = name;
		}
		if (newest_index.empty()) return result;

		const auto index_parsed = json::parse(read_whole_file(reply_dir.combine_file(newest_index)));
		if (!index_parsed || !index_parsed.root.is_object()) return result;

		std::string codemodel_file;
		for (const auto& obj : index_parsed.root["objects"].items())
		{
			if (obj["kind"].text() == "codemodel")
			{
				codemodel_file = std::string(obj["jsonFile"].text());
				break;
			}
		}
		if (codemodel_file.empty()) return result;

		const auto cm_parsed = json::parse(read_whole_file(reply_dir.combine_file(codemodel_file)));
		if (!cm_parsed || !cm_parsed.root.is_object()) return result;

		const auto& configs = cm_parsed.root["configurations"].items();
		if (configs.empty()) return result;

		const json::value* chosen = &configs.front();
		if (!config_filter.empty())
		{
			for (const auto& c : configs)
			{
				if (core::icmp(c["name"].text(), config_filter) == 0)
				{
					chosen = &c;
					break;
				}
			}
		}

		const auto config_name = std::string((*chosen)["name"].text());
		for (const auto& t_ref : (*chosen)["targets"].items())
		{
			const auto json_file = t_ref["jsonFile"].text();
			if (json_file.empty()) continue;
			const auto t_parsed = json::parse(read_whole_file(reply_dir.combine_file(json_file)));
			if (!t_parsed || !t_parsed.root.is_object()) continue;

			const auto& root = t_parsed.root;
			target_info info;
			info.name = std::string(root["name"].text());
			info.type = std::string(root["type"].text());
			info.config = config_name;
			if (info.name.empty() || is_cmake_internal_target(info.name)) continue;

			const auto build_path = root["paths"]["build"].text();
			const auto source_path = root["paths"]["source"].text();
			info.from_dependency = build_path.starts_with("_deps") || build_path.contains("/_deps/") ||
			                       source_path.contains("_deps");

			if (const auto& artifacts = root["artifacts"].items(); !artifacts.empty())
			{
				if (const auto art = artifacts.front()["path"].text(); !art.empty())
					info.artifact_path = resolve_relative_dir(binary_dir, art);
			}

			result.push_back(std::move(info));
		}

		std::ranges::stable_sort(result, [](const target_info& a, const target_info& b)
		{ return core::icmp(a.name, b.name) < 0; });
		return result;
	}

	std::vector<core::file_path> parse_compile_commands_includes(const std::string_view json_text)
	{
		std::vector<core::file_path> out;
		const auto parsed = json::parse(json_text);
		if (!parsed || !parsed.root.is_array()) return out;

		std::set<std::string, core::iless> seen;
		const auto add_dir = [&](const core::file_path& base, const std::string_view raw)
		{
			if (raw.empty()) return;
			const auto resolved = resolve_relative_dir(base, raw);
			if (!resolved.empty() && !seen.contains(resolved))
			{
				seen.insert(resolved);
				out.emplace_back(resolved);
			}
		};

		for (const auto& entry : parsed.root.items())
		{
			if (!entry.is_object()) continue;
			const core::file_path dir{normalize_path(std::string(entry["directory"].text()))};

			std::vector<std::string> tokens;
			if (const auto& args = entry["arguments"]; args.is_array())
			{
				for (const auto& a : args.items()) tokens.emplace_back(a.text());
			}
			else if (const auto cmd = entry["command"].text(); !cmd.empty())
			{
				tokens = split_arguments(cmd);
			}

			for (size_t i = 0; i < tokens.size(); ++i)
			{
				const std::string_view tok = tokens[i];
				if ((tok == "-I" || tok == "/I" || tok == "-isystem" || tok == "/external:I" || tok == "-external:I") &&
				    i + 1 < tokens.size())
				{
					add_dir(dir, tokens[++i]);
				}
				else if ((tok.starts_with("-I") || tok.starts_with("/I")) && tok.size() > 2)
				{
					add_dir(dir, tok.substr(2));
				}
				else if (tok.starts_with("-isystem") && tok.size() > 8)
				{
					add_dir(dir, tok.substr(8));
				}
				else if ((tok.starts_with("/external:I") || tok.starts_with("-external:I")) && tok.size() > 11)
				{
					add_dir(dir, tok.substr(11));
				}
			}
		}
		return out;
	}

	std::vector<core::file_path> read_compile_commands_includes(const core::file_path& binary_dir)
	{
		if (binary_dir.is_empty()) return {};
		const auto path = core::folder_path{binary_dir.str()}.combine_file("compile_commands.json");
		if (!platform::exists(path)) return {};
		return parse_compile_commands_includes(read_whole_file(path));
	}

	std::optional<include_directive> parse_include_directive(std::string_view line)
	{
		while (!line.empty() && (line.front() == ' ' || line.front() == '\t')) line.remove_prefix(1);
		if (line.empty() || line.front() != '#') return std::nullopt;
		line.remove_prefix(1);
		while (!line.empty() && (line.front() == ' ' || line.front() == '\t')) line.remove_prefix(1);
		if (!line.starts_with("include")) return std::nullopt;
		line.remove_prefix(7);
		while (!line.empty() && (line.front() == ' ' || line.front() == '\t')) line.remove_prefix(1);
		if (line.size() < 3) return std::nullopt;
		const char open = line.front();
		if (open != '"' && open != '<') return std::nullopt;
		const char close = open == '"' ? '"' : '>';
		const auto end = line.find(close, 1);
		if (end == std::string_view::npos || end <= 1) return std::nullopt;
		return include_directive{std::string(line.substr(1, end - 1)), open == '<'};
	}

	core::file_path resolve_include_path(const core::file_path& from_file, const std::string_view include_name,
	                                     const bool angled, const std::span<const core::file_path> include_dirs)
	{
		if (include_name.empty()) return {};
		const auto try_under = [&](const core::file_path& dir) -> core::file_path
		{
			if (dir.is_empty()) return {};
			const core::file_path candidate{resolve_relative_dir(dir, include_name)};
			if (platform::exists(candidate) && !platform::is_directory(candidate)) return candidate;
			return {};
		};

		if (!angled && !from_file.is_empty())
		{
			if (auto local = try_under(core::file_path{from_file.folder()}); !local.is_empty()) return local;
		}
		for (const auto& dir : include_dirs)
		{
			if (auto found = try_under(dir); !found.is_empty()) return found;
		}
		if (angled && !from_file.is_empty())
		{
			if (auto local = try_under(core::file_path{from_file.folder()}); !local.is_empty()) return local;
		}
		return {};
	}

	core::file_path find_vs_installation()
	{
		if (!core::windows_path_semantics) return {};
		const auto pf86 = read_env("ProgramFiles(x86)");
		const core::file_path vswhere{(pf86.empty() ? std::string(R"(C:\Program Files (x86))") : pf86) +
		                              R"(\Microsoft Visual Studio\Installer\vswhere.exe)"};
		if (!platform::exists(vswhere)) return {};

		const auto req = host_architecture() == "arm64" ? "Microsoft.VisualStudio.Component.VC.Tools.ARM64"
		                                                : "Microsoft.VisualStudio.Component.VC.Tools.x86.x64";
		std::string err;
		auto out = run_process_capture(vswhere,
		                               {"-latest", "-products", "*", "-requires", req, "-property", "installationPath"},
		                               {}, err);
		if (out.empty())
			out = run_process_capture(vswhere, {"-latest", "-products", "*", "-property", "installationPath"}, {}, err);

		const auto nl = out.find_first_of("\r\n");
		if (nl != std::string::npos) out.resize(nl);
		while (!out.empty() && (out.back() == ' ' || out.back() == '\t')) out.pop_back();
		return out.empty() ? core::file_path{} : core::file_path{out};
	}

	core::file_path find_tool(const std::string_view name, const std::span<const std::string> env)
	{
		if (name.empty()) return {};
		// Check explicit overridden PATH first (e.g. cached MSVC PATH)
		for (const auto& entry : env)
		{
			const auto eq = entry.find('=');
			if (eq == 4 && core::icmp(std::string_view(entry).substr(0, 4), "PATH") == 0)
			{
				if (auto found = find_in_path_list(name, std::string_view(entry).substr(5)); !found.is_empty())
					return found;
			}
		}
		if (auto found = platform::find_executable(name); !found.is_empty()) return found;

		const auto exe_name = platform::executable_file_name(name);
		const std::string_view file_name = exe_name.empty() ? name : std::string_view(exe_name);

		if (core::windows_path_semantics)
		{
			const auto pf = read_env("ProgramFiles");
			const std::string base = pf.empty() ? std::string(R"(C:\Program Files)") : pf;
			for (const auto& rel : {std::format(R"({}\CMake\bin\{})", base, file_name),
			                        std::format(R"({}\LLVM\bin\{})", base, file_name)})
			{
				const core::file_path p{rel};
				if (platform::exists(p)) return p;
			}
			// Check Visual Studio's bundled CMake, Ninja, LLVM and devenv (cached once per process)
			static const core::file_path vs = find_vs_installation();
			if (!vs.is_empty())
			{
				for (const auto& sub : {R"(Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin)",
				                        R"(Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja)",
				                        R"(VC\Tools\Llvm\x64\bin)", R"(Common7\IDE)"})
				{
					const auto candidate = core::folder_path{vs.str()}.combine(sub).combine_file(file_name);
					if (platform::exists(candidate)) return candidate;
				}
			}
		}
		else
		{
			for (const auto dir : {"/opt/homebrew/bin", "/opt/homebrew/opt/llvm/bin", "/usr/local/bin",
			                       "/Applications/CMake.app/Contents/bin", "/usr/bin"})
			{
				const auto candidate = core::folder_path{dir}.combine_file(file_name);
				if (platform::exists(candidate) && !platform::is_directory(candidate)) return candidate;
			}
		}
		return {};
	}

}
