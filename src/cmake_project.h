// cmake_project.h — Pure CMake project discovery: presets evaluation, the CMake File API codemodel reader, and
// compile_commands.json include paths.
//
// Opening a folder never runs CMake or any project script: discovery reads CMakePresets.json /
// CMakeUserPresets.json and any existing File API reply as data.

#pragma once

namespace cmake
{
	struct configure_preset
	{
		std::string name;
		std::string display_name;
		std::string description;
		std::string generator;
		std::string binary_dir;
		std::string architecture; // x64, x86, arm64, or empty for host default
		std::string build_type;   // Debug, Release, RelWithDebInfo, MinSizeRel, or empty
		std::string c_compiler;
		std::string cxx_compiler;
		bool hidden = false;
		bool multi_config = false;
		bool synthetic = false; // synthesized from CMakeLists.txt when no presets file exists

		[[nodiscard]] std::string label() const { return display_name.empty() ? name : display_name; }
		[[nodiscard]] bool is_debug() const;
		[[nodiscard]] bool needs_msvc_env(std::string_view host = {}) const;
		[[nodiscard]] std::string effective_architecture() const;
	};

	struct build_preset
	{
		std::string name;
		std::string display_name;
		std::string configure_preset;
		std::string configuration; // multi-config configuration name (Debug, RelWithDebInfo, ...)
		std::vector<std::string> targets;
		bool hidden = false;
		bool synthetic = false;

		[[nodiscard]] std::string label() const { return display_name.empty() ? name : display_name; }
	};

	struct test_preset
	{
		std::string name;
		std::string display_name;
		std::string configure_preset;
		std::string configuration;
		bool hidden = false;
		bool synthetic = false;

		[[nodiscard]] std::string label() const { return display_name.empty() ? name : display_name; }
	};

	struct target_info
	{
		std::string name;
		std::string type;          // EXECUTABLE, STATIC_LIBRARY, SHARED_LIBRARY, MODULE_LIBRARY, ...
		std::string artifact_path; // resolved full path to primary binary artifact
		std::string config;        // configuration name in codemodel
		bool from_dependency = false;

		[[nodiscard]] bool is_executable() const { return type == "EXECUTABLE"; }
		[[nodiscard]] bool is_runnable() const { return is_executable() && !artifact_path.empty(); }
		[[nodiscard]] bool looks_like_test() const;
	};

	struct project
	{
		bool valid = false;
		bool has_presets = false;
		bool has_cmakelists = false;
		std::string name;
		core::file_path root;
		std::vector<configure_preset> configure_presets;
		std::vector<build_preset> build_presets;
		std::vector<test_preset> test_presets;
		std::vector<target_info> targets;
		std::vector<core::file_path> include_dirs; // harvested from compile_commands.json

		[[nodiscard]] const configure_preset* find_configure(std::string_view preset_name) const;
		[[nodiscard]] const build_preset* find_build_for(std::string_view configure_name,
		                                                 std::string_view preferred_build = {}) const;
		[[nodiscard]] std::vector<const test_preset*> test_presets_for(std::string_view configure_name) const;
		[[nodiscard]] const configure_preset* default_configure_preset() const;
		[[nodiscard]] std::vector<const target_info*> runnable_targets() const;
		[[nodiscard]] const target_info* default_run_target(std::string_view preferred = {}) const;
	};

	// Host values matching CMake's ${hostSystemName} ("Windows", "Linux", "Darwin") and architecture ("x64", "arm64")
	[[nodiscard]] std::string_view host_system_name();
	[[nodiscard]] std::string_view host_architecture();

	// Whether folder looks like a CMake project (CMakePresets.json, CMakeUserPresets.json, or CMakeLists.txt)
	[[nodiscard]] bool is_cmake_project(const core::file_path& folder);

	// Reads CMakePresets.json / CMakeUserPresets.json (plus includes) or synthesizes Debug/Release from CMakeLists.txt.
	// Never runs a subprocess or writes to disk.
	[[nodiscard]] project discover_project(const core::file_path& root, std::string_view host = host_system_name());

	// Pure JSON parser for CMakePresets.json (and optional CMakeUserPresets.json) text, exposed for unit tests
	[[nodiscard]] project parse_presets_json(const core::file_path& root, std::string_view presets_json,
	                                         std::string_view user_presets_json = {},
	                                         std::string_view host = host_system_name());

	// Writes <binary_dir>/.cmake/api/v1/query/codemodel-v2 (0 bytes) before configure so CMake emits codemodel replies
	bool ensure_file_api_query(const core::file_path& binary_dir);

	// Reads existing CMake File API codemodel-v2 replies from <binary_dir>/.cmake/api/v1/reply/
	[[nodiscard]] std::vector<target_info> read_file_api_targets(const core::file_path& binary_dir,
	                                                             std::string_view config_filter = {});

	// Reads include directories (-I, /I, -isystem) from <binary_dir>/compile_commands.json
	[[nodiscard]] std::vector<core::file_path> read_compile_commands_includes(const core::file_path& binary_dir);
	[[nodiscard]] std::vector<core::file_path> parse_compile_commands_includes(std::string_view json_text);

	struct include_directive
	{
		std::string name;
		bool angled = false;
	};

	// Extracts the path from a `#include "foo.h"` or `#include <foo/bar.h>` line, if present
	[[nodiscard]] std::optional<include_directive> parse_include_directive(std::string_view line);

	// Resolves a #include "name" or #include <name> target against the source's folder and include directories
	[[nodiscard]] core::file_path resolve_include_path(const core::file_path& from_file, std::string_view include_name,
	                                                   bool angled, std::span<const core::file_path> include_dirs);

	// Looks up an executable on PATH, in an optional env's PATH, and in standard Visual Studio / LLVM / Homebrew dirs
	[[nodiscard]] core::file_path find_tool(std::string_view name, std::span<const std::string> env = {});

	// Locates Visual Studio's installation directory on Windows via vswhere.exe (empty on other hosts or if absent)
	[[nodiscard]] core::file_path find_vs_installation();
}
