// code_model.cpp — File classification, workspace summary statistics and formatting helpers.

#include "pch.h"
#include "code_model.h"

namespace code
{
	namespace
	{
		std::string_view extension_of(const std::string_view name)
		{
			const auto sep = name.find_last_of("\\/");
			const auto base = sep == std::string_view::npos ? name : name.substr(sep + 1);
			const auto dot = base.rfind('.');
			if (dot == std::string_view::npos || dot == 0 || dot + 1 >= base.size()) return {};
			return base.substr(dot);
		}

		// Whether a folder of path, not its file name, is one of names
		bool in_folder_named(const std::string_view path, const std::span<const std::string_view> names)
		{
			size_t start = 0;
			for (auto sep = path.find_first_of("\\/"); sep != std::string_view::npos;
			     sep = path.find_first_of("\\/", start))
			{
				const auto folder = path.substr(start, sep - start);
				if (std::ranges::any_of(names, [&](const std::string_view n) { return core::icmp(folder, n) == 0; }))
					return true;
				start = sep + 1;
			}
			return false;
		}

		std::string_view name_of(const std::string_view path)
		{
			const auto sep = path.find_last_of("\\/");
			return sep == std::string_view::npos ? path : path.substr(sep + 1);
		}

		bool ends_with_any(const std::string_view name, const std::span<const std::string_view> endings)
		{
			return std::ranges::any_of(endings, [&](const std::string_view e)
			{ return name.size() >= e.size() && core::icmp(name.substr(name.size() - e.size()), e) == 0; });
		}
	}

	bool is_generated_or_vendored(const std::string_view rel_path) noexcept
	{
		static constexpr std::array<std::string_view, 12> folders = {"generated",   "vendor",       "vendors",
		                                                             "third_party", "third-party",  "thirdparty",
		                                                             "3rdparty",    "external",     "externals",
		                                                             "extern",      "node_modules", "wtl"};
		static constexpr std::array<std::string_view, 8> endings = {".g.cs",   ".designer.cs", "_rtcd.h",
		                                                            ".pb.h",   ".pb.cc",       "_pb2.py",
		                                                            ".min.js", ".generated.h"};
		// A hidden folder holds a tool's own files - a vendored .dd, .yarn or .mvn - but .github the project's
		for (size_t start = 0, sep = rel_path.find_first_of("\\/"); sep != std::string_view::npos;
		     start = sep + 1, sep = rel_path.find_first_of("\\/", start))
		{
			const auto folder = rel_path.substr(start, sep - start);
			if (folder.size() > 1 && folder.front() == '.' && folder != ".." && core::icmp(folder, ".github") != 0)
				return true;
		}
		return in_folder_named(rel_path, folders) || ends_with_any(name_of(rel_path), endings);
	}

	bool is_implementation_part(const std::string_view rel_path) noexcept
	{
		static constexpr std::array<std::string_view, 5> folders = {"detail", "details", "impl", "internal", "inl"};
		static constexpr std::array<std::string_view, 8> endings = {"-inl.h", "_inl.h",  ".inl",    ".ipp",
		                                                            ".tpp",   "_impl.h", "-impl.h", ".impl.h"};
		return in_folder_named(rel_path, folders) || ends_with_any(name_of(rel_path), endings);
	}

	source_lang language_of(const std::string_view path_or_name)
	{
		const auto ext = extension_of(path_or_name);
		if (ext.empty()) return source_lang::none;

		if (core::icmp(ext, ".cpp") == 0 || core::icmp(ext, ".cc") == 0 || core::icmp(ext, ".cxx") == 0 ||
		    core::icmp(ext, ".c") == 0 || core::icmp(ext, ".h") == 0 || core::icmp(ext, ".hpp") == 0 ||
		    core::icmp(ext, ".hh") == 0 || core::icmp(ext, ".hxx") == 0 || core::icmp(ext, ".inl") == 0 ||
		    core::icmp(ext, ".ixx") == 0 || core::icmp(ext, ".m") == 0 || core::icmp(ext, ".mm") == 0 ||
		    core::icmp(ext, ".cu") == 0)
			return source_lang::cpp;

		if (core::icmp(ext, ".rs") == 0) return source_lang::rust;
		if (core::icmp(ext, ".cs") == 0) return source_lang::csharp;
		if (core::icmp(ext, ".ts") == 0 || core::icmp(ext, ".tsx") == 0 || core::icmp(ext, ".js") == 0 ||
		    core::icmp(ext, ".jsx") == 0 || core::icmp(ext, ".mjs") == 0 || core::icmp(ext, ".cjs") == 0)
			return source_lang::typescript;
		if (core::icmp(ext, ".py") == 0 || core::icmp(ext, ".pyw") == 0) return source_lang::python;

		return source_lang::none;
	}

	std::string_view language_name(const source_lang lang)
	{
		switch (lang)
		{
		case source_lang::cpp: return "C/C++";
		case source_lang::rust: return "Rust";
		case source_lang::csharp: return "C#";
		case source_lang::typescript: return "TypeScript/JS";
		case source_lang::python: return "Python";
		default: return "Other";
		}
	}

	bool is_code_category(const category c) noexcept
	{
		return c == category::cpp_source || c == category::cpp_header || c == category::rust || c == category::csharp ||
		       c == category::typescript || c == category::scripts;
	}

	category classify_file(const std::string_view name)
	{
		if (core::icmp(name, "CMakeLists.txt") == 0 || core::icmp(name, "CMakePresets.json") == 0 ||
		    core::icmp(name, "CMakeUserPresets.json") == 0 || core::icmp(name, "Makefile") == 0 ||
		    core::icmp(name, "meson.build") == 0 || core::icmp(name, "dd.psd1") == 0 ||
		    core::icmp(name, "dd") == 0 || core::icmp(name, "Cargo.toml") == 0 || core::icmp(name, "Cargo.lock") == 0 ||
		    core::icmp(name, "package.json") == 0 || core::icmp(name, "tsconfig.json") == 0 ||
		    core::icmp(name, "pyproject.toml") == 0 || core::icmp(name, "go.mod") == 0 ||
		    core::icmp(name, "Justfile") == 0)
			return category::build;

		const auto ext = extension_of(name);
		if (ext.empty()) return category::other;

		// C/C++ implementation sources
		if (core::icmp(ext, ".cpp") == 0 || core::icmp(ext, ".cc") == 0 || core::icmp(ext, ".cxx") == 0 ||
		    core::icmp(ext, ".c") == 0 || core::icmp(ext, ".m") == 0 || core::icmp(ext, ".mm") == 0 ||
		    core::icmp(ext, ".ixx") == 0 || core::icmp(ext, ".cu") == 0)
			return category::cpp_source;

		// C/C++ headers
		if (core::icmp(ext, ".h") == 0 || core::icmp(ext, ".hpp") == 0 || core::icmp(ext, ".hh") == 0 ||
		    core::icmp(ext, ".hxx") == 0 || core::icmp(ext, ".inl") == 0 || core::icmp(ext, ".tpp") == 0 ||
		    core::icmp(ext, ".ipp") == 0)
			return category::cpp_header;

		// Rust
		if (core::icmp(ext, ".rs") == 0) return category::rust;

		// C#
		if (core::icmp(ext, ".cs") == 0) return category::csharp;

		// TypeScript / JavaScript
		if (core::icmp(ext, ".ts") == 0 || core::icmp(ext, ".tsx") == 0 || core::icmp(ext, ".js") == 0 ||
		    core::icmp(ext, ".jsx") == 0 || core::icmp(ext, ".mjs") == 0 || core::icmp(ext, ".cjs") == 0)
			return category::typescript;

		// Build & project files
		if (core::icmp(ext, ".cmake") == 0 || core::icmp(ext, ".ninja") == 0 || core::icmp(ext, ".gn") == 0 ||
		    core::icmp(ext, ".gni") == 0 || core::icmp(ext, ".vcxproj") == 0 || core::icmp(ext, ".sln") == 0 ||
		    core::icmp(ext, ".csproj") == 0 || core::icmp(ext, ".fsproj") == 0 || core::icmp(ext, ".props") == 0 ||
		    core::icmp(ext, ".targets") == 0 || core::icmp(ext, ".mk") == 0 || core::icmp(ext, ".just") == 0)
			return category::build;

		// Docs
		if (core::icmp(ext, ".md") == 0 || core::icmp(ext, ".markdown") == 0 || core::icmp(ext, ".txt") == 0 ||
		    core::icmp(ext, ".rst") == 0 || core::icmp(ext, ".adoc") == 0)
			return category::docs;

		// Scripts & other languages
		if (core::icmp(ext, ".py") == 0 || core::icmp(ext, ".pyw") == 0 || core::icmp(ext, ".ps1") == 0 ||
		    core::icmp(ext, ".psm1") == 0 || core::icmp(ext, ".psd1") == 0 || core::icmp(ext, ".sh") == 0 ||
		    core::icmp(ext, ".bat") == 0 || core::icmp(ext, ".cmd") == 0 || core::icmp(ext, ".go") == 0 ||
		    core::icmp(ext, ".asm") == 0 || core::icmp(ext, ".s") == 0)
			return category::scripts;

		// Structured data, config & shaders
		if (core::icmp(ext, ".json") == 0 || core::icmp(ext, ".xml") == 0 || core::icmp(ext, ".yaml") == 0 ||
		    core::icmp(ext, ".yml") == 0 || core::icmp(ext, ".toml") == 0 || core::icmp(ext, ".csv") == 0 ||
		    core::icmp(ext, ".ini") == 0 || core::icmp(ext, ".sql") == 0 || core::icmp(ext, ".hlsl") == 0 ||
		    core::icmp(ext, ".hlsli") == 0 || core::icmp(ext, ".glsl") == 0 || core::icmp(ext, ".rc") == 0 ||
		    core::icmp(ext, ".html") == 0 || core::icmp(ext, ".css") == 0)
			return category::data;

		return category::other;
	}

	std::string_view category_name(const category c)
	{
		switch (c)
		{
		case category::cpp_source: return "C/C++ Sources";
		case category::cpp_header: return "C/C++ Headers";
		case category::rust: return "Rust";
		case category::csharp: return "C#";
		case category::typescript: return "TypeScript & JS";
		case category::build: return "Build & Project";
		case category::docs: return "Docs & Markdown";
		case category::scripts: return "Python & Scripts";
		case category::data: return "Config & Web";
		default: return "Other Files";
		}
	}

	std::string_view category_short_name(const category c)
	{
		switch (c)
		{
		case category::cpp_source: return "C++";
		case category::cpp_header: return "Headers";
		case category::rust: return "Rust";
		case category::csharp: return "C#";
		case category::typescript: return "TS/JS";
		case category::build: return "Build";
		case category::docs: return "Docs";
		case category::scripts: return "Scripts";
		case category::data: return "Data";
		default: return "Other";
		}
	}

	core::color32 category_color(const category c)
	{
		switch (c)
		{
		case category::cpp_source: return core::rgba(86, 156, 214);  // VS Code blue
		case category::cpp_header: return core::rgba(197, 134, 192); // VS Code purple
		case category::rust: return core::rgba(222, 122, 74);        // Rust terracotta
		case category::csharp: return core::rgba(104, 194, 114);     // .NET emerald
		case category::typescript: return core::rgba(232, 202, 84);  // TS/JS gold
		case category::build: return core::rgba(218, 156, 86);       // warm amber
		case category::docs: return core::rgba(78, 201, 176);        // teal
		case category::scripts: return core::rgba(148, 202, 128);    // sage green
		case category::data: return core::rgba(186, 176, 132);       // muted sand
		default: return core::rgba(130, 142, 156);                   // muted slate
		}
	}

	std::string format_day(const uint32_t day)
	{
		if (day == 0) return {};
		const auto d = core::date_t::from_days(day).date();
		static constexpr const char* months[12] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun",
		                                           "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
		const auto m = std::clamp(d.month, 1, 12) - 1;
		return std::format("{} {} {}", d.day, months[m], d.year);
	}

	std::string format_short_day(const uint32_t day)
	{
		if (day == 0) return {};
		const auto d = core::date_t::from_days(day).date();
		static constexpr const char* months[12] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun",
		                                           "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
		const auto m = std::clamp(d.month, 1, 12) - 1;
		return std::format("{} {}", months[m], d.day);
	}

	std::string format_bytes(const uint64_t bytes)
	{
		if (bytes < 1024) return std::format("{} B", bytes);
		if (bytes < 1024ull * 1024) return std::format("{:.1f} KB", static_cast<double>(bytes) / 1024.0);
		if (bytes < 1024ull * 1024 * 1024)
			return std::format("{:.1f} MB", static_cast<double>(bytes) / (1024.0 * 1024.0));
		return std::format("{:.2f} GB", static_cast<double>(bytes) / (1024.0 * 1024.0 * 1024.0));
	}

	workspace_stats collect_workspace_stats(const index_item_ptr& root)
	{
		workspace_stats stats;
		if (!root) return stats;

		std::unordered_map<uint32_t, std::pair<uint32_t, uint64_t>> by_day;
		std::vector<const index_item*> stack;
		stack.reserve(256);
		for (const auto& c : root->children)
			if (c) stack.push_back(c.get());

		while (!stack.empty())
		{
			const auto* item = stack.back();
			stack.pop_back();
			if (item->is_deleted) continue;

			if (item->is_folder)
			{
				++stats.total_folders;
				for (const auto& c : item->children)
					if (c) stack.push_back(c.get());
				continue;
			}

			++stats.total_files;
			stats.total_bytes += item->file_size;

			const auto cat = classify_file(item->name);
			auto& cs = stats.categories[static_cast<size_t>(cat)];
			++cs.files;
			cs.bytes += item->file_size;
			if (item->file_size >= cs.largest_bytes)
			{
				cs.largest_bytes = item->file_size;
				cs.largest_name = item->name;
			}

			if (const auto day = ticks_to_day(item->modified_time); day > 0)
			{
				auto& b = by_day[day];
				++b.first;
				b.second += item->file_size;
			}
		}

		stats.mtime_days.reserve(by_day.size());
		stats.mtime_by_day.reserve(by_day.size());
		for (const auto& [day, pair] : by_day)
		{
			stats.mtime_days.push_back({day, pair.first, pair.second});
			stats.mtime_by_day.emplace(day, pair.first);
		}
		std::ranges::sort(stats.mtime_days, [](const day_mtime_bucket& a, const day_mtime_bucket& b)
		{ return a.day > b.day; });
		return stats;
	}

	std::string sidebar_filter::describe() const
	{
		if (file_category && day != 0)
			return std::format("{} · {}", category_short_name(*file_category), format_short_day(day));
		if (file_category) return std::string(category_name(*file_category));
		if (day != 0) return format_day(day);
		return {};
	}
}
