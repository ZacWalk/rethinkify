// quick_open.h — What the address box offers in dde: files by name, and after a prefix, commands ('>'), a line (':'),
// a symbol in the file ('@') or the workspace ('#'), and text in files ('%'); the picks the breadcrumbs, Open Recent
// and Choose Repository open; and the snapshots matching reads off the UI thread.

#pragma once

#include "app.h"
#include "cpp_index.h"
#include "workspace.h"
#include "libdesktop/core/fuzzy.h"
#include "libdesktop/ui/completion.h"

class app_state;

namespace quick_open
{
	// A file the index holds, as matching needs it: its path relative to the root, where its name starts in that, and
	// the repository it is in.
	struct file_entry
	{
		std::string relative;
		uint32_t name = 0;
		int16_t repository = -1;
		// README.md or AGENTS.md at its repository's root, which a query naming the repository puts first
		bool repository_document = false;
	};

	// Every file the index holds when it is taken, which matching reads off the UI thread while the tree changes.
	struct file_catalog
	{
		core::file_path root;
		std::vector<file_entry> files;
		std::vector<std::string> repositories;

		[[nodiscard]] size_t bytes() const;
		[[nodiscard]] core::file_path path(const file_entry& f) const;
	};

	using file_catalog_ptr = std::shared_ptr<const file_catalog>;

	[[nodiscard]] file_catalog_ptr make_catalog(const index_item_ptr& root, std::span<const repository> repos);

	// A query that names a place in a file as well: "app.cpp:42", "app.cpp:42:7".
	struct position
	{
		std::string_view pattern;
		int line = -1;
		int column = -1;
	};

	[[nodiscard]] position parse_position(std::string_view text);

	struct file_match
	{
		uint32_t index = 0;
		int score = 0;
	};

	// The files matching a query, best first, at most limit of them; empty once overtaken.
	[[nodiscard]] std::vector<file_match> rank_files(const file_catalog& c, const core::fuzzy::query& q, size_t limit,
	                                                 core::fuzzy::scratch& s,
	                                                 const std::function<bool()>& overtaken = {});

	// What finding a file matches against, taken on the UI thread.
	struct file_snapshot
	{
		struct repository_row
		{
			std::string name;
			core::file_path path;
			std::string status;
		};

		file_catalog_ptr catalog;
		// Most recent first, the document on screen left out
		std::vector<core::file_path> recent;
		std::vector<core::file_path> folders;
		std::vector<repository_row> repositories;
		// Open Folder's keys, which its item shows
		std::string open_folder_keys;
		// Where the results' actions go; none for a measurement
		std::weak_ptr<app_state> app;
	};

	// The files provider's answer, off the UI thread: with nothing typed the files and folders opened recently, else
	// the recently opened files that match, then every other file that does, then the repositories it names.
	[[nodiscard]] ui::completion_results find_files(const ui::completion_query& q, const file_snapshot& s);

	// A symbol as '@' lists it.
	struct symbol_entry
	{
		std::string name;
		std::string scope;
		std::string_view kind;
		int line = 0;
		int column = 0;
		int length = 0;
	};

	// The C/C++ index's declarations across the workspace as the index was last built, which '#' matches off the UI
	// thread: each name and scope stored once, and a symbol as indexes into them.
	struct symbol_catalog
	{
		struct entry
		{
			uint32_t name = 0;
			uint32_t scope = 0;
			uint32_t file = 0;
			uint32_t line = 0;
			uint32_t column = 0;
			cpp::symbol_kind kind = cpp::symbol_kind::unknown;
			bool definition = false;
		};

		std::vector<std::string> strings;
		std::vector<std::string> files;
		std::vector<entry> symbols;

		[[nodiscard]] size_t bytes() const;
	};

	using symbol_catalog_ptr = std::shared_ptr<const symbol_catalog>;

	// Taken on the worker that built the index, before anything else can change it.
	[[nodiscard]] symbol_catalog_ptr make_symbol_catalog(const cpp::index& index);

	// '#''s answer, off the UI thread: the declarations whose names match, best first.
	[[nodiscard]] ui::completion_results find_workspace_symbols(const ui::completion_query& q,
	                                                            const symbol_catalog& catalog,
	                                                            const core::file_path& root,
	                                                            const std::weak_ptr<app_state>& app);

	// A Markdown document's headings, '#' to '######' outside fenced code, as symbols.
	[[nodiscard]] std::vector<symbol_entry> markdown_headings(const std::vector<std::string>& lines);

	// Text found in a document, '/' and F3: where each match is - its line, and its byte column and length there
	struct text_match
	{
		int line = 0;
		int column = 0;
		int length = 0;

		bool operator==(const text_match&) const = default;
	};

	// Case counts only where the text has a capital letter in it, as an editor's smart case has it
	[[nodiscard]] bool matches_case(std::string_view text);
	// Every match of text in the lines, in order and never overlapping, at most limit of them
	[[nodiscard]] std::vector<text_match> find_text(std::span<const std::string> lines, std::string_view text,
	                                                size_t limit = std::numeric_limits<size_t>::max());
	// The match after a selection, or going back the one before it, wrapping round past either end; -1 for none
	[[nodiscard]] int next_match(std::span<const text_match> matches, const ui::text_selection& selection,
	                             bool forward);

	// The router the address box asks, with every prefix registered.
	[[nodiscard]] std::shared_ptr<ui::completion_router> make_router(app_state& app);

	// The picks that answer in place of the router: a folder's entries, for a breadcrumb; the folders opened before;
	// the repositories dd can run in.
	[[nodiscard]] ui::completion_provider_ptr folder_pick(app_state& app, const core::file_path& folder);
	[[nodiscard]] ui::completion_provider_ptr recent_folders(app_state& app);
	[[nodiscard]] ui::completion_provider_ptr repository_pick(app_state& app);

	// /index[:<folder>]: indexes a folder as dde does and times quick open over it, printing what it measured.
	int run_benchmark(std::string_view folder);
}
