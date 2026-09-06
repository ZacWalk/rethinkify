// deps.h — Dependencies a change adds to a manifest, and whether each exists in its public registry: a name an
// assistant invented, or one a typo-squatter registered last week, is caught before anything installs it.
#pragma once

#include "code_model.h"

namespace deps
{
	enum class ecosystem : uint8_t
	{
		crates,
		npm,
		pypi,
		nuget,
		vcpkg,
		cmake,
		dd
	};

	struct dependency
	{
		ecosystem eco = ecosystem::npm;
		std::string name;
		std::string version; // as written, may be empty
		int line = -1;       // 0-based line in the text read
	};

	// "crates.io", "npm", "PyPI", "NuGet", "vcpkg", "CMake", "dd"
	[[nodiscard]] std::string_view ecosystem_name(ecosystem e);

	// Whether a file's dependencies are read: Cargo.toml, package.json, *.csproj, *.fsproj, Directory.Packages.props,
	// packages.config, requirements*.txt, pyproject.toml, vcpkg.json, CMakeLists.txt, *.cmake, dd-dependencies.json
	[[nodiscard]] bool is_dependency_manifest(std::string_view file_name);

	[[nodiscard]] std::vector<dependency> read_dependencies(std::string_view file_name, std::string_view text);
	// In current but not baseline (same ecosystem and name, case-insensitive for nuget/pypi), with current lines
	[[nodiscard]] std::vector<dependency> added_dependencies(std::string_view file_name, std::string_view baseline,
	                                                         std::string_view current);

	struct verdict
	{
		bool checked = false; // a registry answered
		bool exists = false;
		uint32_t created_day = 0; // days since 1601-01-01; 0 unknown
		int64_t downloads = -1;   // -1 unknown
		std::string error;        // why it could not be checked
		[[nodiscard]] bool very_new(uint32_t today) const
		{
			return created_day != 0 && today >= created_day && today - created_day < 30;
		}
		[[nodiscard]] bool little_used() const { return downloads >= 0 && downloads < 1000; }
	};

	[[nodiscard]] bool can_check_online(ecosystem e); // crates, npm, pypi, nuget
	[[nodiscard]] std::string registry_url(ecosystem e, std::string_view name);
	[[nodiscard]] verdict parse_registry_response(ecosystem e, int status, std::string_view body);
	// Blocking: platform::fetch on a worker thread, with a User-Agent of "rethinkify (https://rethinkify.com)"
	[[nodiscard]] verdict check_online(ecosystem e, std::string_view name);

	// The day of an ISO 8601 date, YYYY-MM-DD and whatever follows, in days since 1601-01-01; 0 for no date
	[[nodiscard]] uint32_t iso_day(std::string_view text);

	// A line of TOML as manifests write it: a [table] or [[array]] header, whose key is empty, or a key = value pair
	// in the table above it. A value is its text as written, and runs on over the lines a multi-line array, inline
	// table or string spans, so a key on one of those lines is never mistaken for the table's own.
	struct toml_entry
	{
		std::string_view table;   // the header as written, e.g. package, target.'cfg(unix)'.dependencies
		std::string_view key;     // dotted and quoted as written, e.g. serde, serde.workspace, "my-key"
		std::string_view value;   // e.g. "1.0", { version = "1" }, [ "a", "b" ]
		int line = 0;             // 0-based line of the header or key
		bool array_table = false; // the table is a [[header]]
	};

	void read_toml(std::string_view text, core::function_ref<void(const toml_entry&)> each);
	// A dotted name's parts, trimmed and unquoted: target.'cfg(unix)'.dependencies is target, cfg(unix), dependencies
	[[nodiscard]] std::vector<std::string_view> toml_parts(std::string_view dotted);
	// A string value's text without its quotes, escapes as written; empty for a value that is not a string
	[[nodiscard]] std::string_view toml_string(std::string_view value);
	// The value of a key in an inline table, { version = "1", path = "../x" }, as written; empty where it has none
	[[nodiscard]] std::string_view toml_inline_value(std::string_view table, std::string_view key);
	// Each string in an array value, unquoted, with the offset of its opening quote in the array's text
	void toml_strings(std::string_view array, core::function_ref<void(std::string_view text, size_t offset)> each);
}
