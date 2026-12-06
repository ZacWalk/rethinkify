// projects.h — The projects a folder holds, found from the manifests its index lists, and the console command lines
// that run, build and test each. Detection reads small text files and runs nothing; the commands run only when asked.
#pragma once

#include "cmake_project.h"

namespace projects
{
	enum class kind : uint8_t
	{
		dd,
		just,
		make,
		cmake,
		cargo,
		dotnet,
		node,
		python
	};

	enum class shell : uint8_t
	{
		powershell,
		sh
	};

	struct project
	{
		core::file_path folder; // where its commands run
		std::string name;       // the package/crate/project name, else the folder's name
		std::string repository; // the repository it is in, empty outside any
		kind type = kind::cmake;
		std::string detail; // one short line, e.g. "dd · run builds and launches", "Cargo · binary", ".NET · Exe"
		std::string run;    // console command line in the shell; empty where it cannot be run
		std::string build;
		std::string test;
		int depth = 0;           // folders below its repository's root (0 = the root)
		bool needs_msvc = false; // a CMake preset that needs Visual Studio's environment (Windows, Ninja/NMake + cl)
		std::string msvc_arch;   // x64, arm64, x86 when needs_msvc
	};

	// "dd", "just", "make", "CMake", "Cargo", ".NET", "Node", "Python"
	[[nodiscard]] std::string_view kind_name(kind k);

	// Whether detection reads a file of this name: dd.ps1, dd, justfile, Justfile, .justfile, Makefile, makefile,
	// GNUmakefile, CMakeLists.txt, CMakePresets.json, Cargo.toml, *.csproj, *.fsproj, *.sln, package.json,
	// pyproject.toml, setup.py
	[[nodiscard]] bool is_manifest_name(std::string_view file_name);

	using read_text = std::function<std::string(const core::file_path& path)>; // a small file's text, empty if none
	using file_exists = std::function<bool(const core::file_path& path)>;      // whether a file or a folder is there

	struct detect_input
	{
		// Repository roots: the workspace's repositories, or the folder itself
		std::vector<core::file_path> repositories;
		std::vector<std::string> repository_names; // parallel to repositories
		std::vector<core::file_path> manifests;    // every manifest file the folder index holds (absolute paths)
		shell sh = shell::powershell;
		std::string host = std::string(cmake::host_system_name());
		int max_depth = 4;
	};

	// Projects in display order: each repository's root project first, then its nested ones by path.
	[[nodiscard]] std::vector<project> detect(const detect_input& in, const read_text& read, const file_exists& exists);

	// The PowerShell lines that put Visual Studio's developer environment into the console before a CMake command:
	// Import-Module of <vs>\Common7\Tools\Microsoft.VisualStudio.DevShell.dll, then Enter-VsDevShell -VsInstallPath <vs>
	// -SkipAutomaticLocation -DevCmdArguments '-arch=<arch> -host_arch=x64', ending with "; " so a command can follow
	[[nodiscard]] std::string msvc_prefix(const core::file_path& vs_install, std::string_view arch);

	[[nodiscard]] std::string powershell_quote(std::string_view text); // single-quoted, ' doubled
	[[nodiscard]] std::string sh_quote(std::string_view text);         // single-quoted, ' as '\''
}
