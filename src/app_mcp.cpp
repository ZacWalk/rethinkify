// app_mcp.cpp — Rethinkify's MCP server state, document/navigation/workspace tools, Change Briefing and Code Quality.

#include "pch.h"

#include "app.h"
#include "document.h"
#include "commands.h"
#include "view_doc.h"
#include "view_doc_edit.h"
#include "view_list.h"
#include "view_list_files.h"
#include "app_state.h"

std::vector<std::string> app_state::agent_busy()
{
	std::vector<std::string> result;
	if (_indexing > 0) result.emplace_back("indexing the folder");
	if (_cpp_index_building) result.emplace_back("indexing C/C++ symbols and reverse index");
	if (_explore_building) result.emplace_back("building Explore model");
	if (_git && _git->busy()) result.emplace_back("reading git's status");
	if (_git_history && _git_history->busy()) result.emplace_back("reading git commit history");
	if (_review_building || _review_due_ms != 0) result.emplace_back("reading the changes for the review");
	if (_checkpoint_pending) result.emplace_back("setting the checkpoint");
	if (_trends_building) result.emplace_back("reading the trends from history");
	if (!_dependency_checks_running.empty()) result.emplace_back("checking new dependencies online");
	if (_changes_pending)
		result.emplace_back(_changes_against_disk ? "reading the file on disk to compare"
		                                          : "reading the file's changes against the baseline");
	if (_disk_listing || disk_changes_pending()) result.emplace_back("following changes on disk");
	if (_search_due_ms != 0 || _search_shown != _search_generation->load()) result.emplace_back("searching the files");
	return result;
}

// What the window shows, for ui_state and the tools that act: the folder, the document and how it shows, the panel
// beside it, the review's state and where the keyboard is; the message bar in the text alone
std::string app_state::agent_view(core::json::writer& json, size_t /*listed*/)
{
	const auto item = active_item();
	const auto document = item && !item->path.is_empty() ? item->path.str() : std::string{};
	const auto modified = doc() && doc()->is_modified();
	const auto mode = get_mode();
	const std::string_view view = _explore_shown      ? "explore"
	                              : _changes_shown    ? (_changes_against_disk ? "compare with disk" : "changes")
	                              : is_markdown(mode) ? "markdown"
	                              : is_csv(mode)      ? "csv"
	                              : is_hex(mode)      ? "hex"
	                                                  : "text";
	const std::string_view panel = is_search(mode) ? "search" : (_changes_panel ? "review" : "files");
	std::string_view keyboard = "editor";
	switch (_focus)
	{
	case view_focus::text: break;
	case view_focus::list:
		keyboard = is_search(mode) ? "search panel" : (_changes_panel ? "review queue" : "folder browser");
		break;
	case view_focus::address: keyboard = "address box"; break;
	case view_focus::diff: keyboard = "changes"; break;
	case view_focus::explore: keyboard = "explore"; break;
	}
	const auto* repo = target_repository();
	int left = 0;
	if (_review)
		for (const auto& f : _review->files)
			if (!is_file_reviewed(f.path)) ++left;

	json.text("folder", root_item() ? root_item()->path.str() : std::string{});
	if (document.empty()) json.key("document").null();
	else json.text("document", document);
	json.boolean("modified", modified);
	json.text("view", view);
	json.text("mode", _navigating ? "navigate" : "edit");
	json.text("panel", panel);
	if (is_search(mode)) json.text("search", _pending_search_text);
	json.text("keyboard", keyboard);
	if (repo) json.text("repository", repo->name);
	if (const auto p = document_project(); p >= 0) json.text("project", _projects[static_cast<size_t>(p)].name);
	json.integer("projects", static_cast<int64_t>(_projects.size()));
	json.text("baseline", baseline_label());
	json.integer("review_left", left);
	json.integer("notes", static_cast<int64_t>(_notes.size()));
	json.integer("zoom", zoom_percent());
	json.boolean("full_screen", _full_screen);
	json.boolean("sidebar_overview", _sidebar_overview_visible);
	if (_files_view && _files_view->filter().active()) json.text("sidebar_filter", _files_view->filter().describe());
	if (_explore_shown && _explore_view)
	{
		const auto l = _explore_view->active_lens();
		const auto c = _explore_view->active_color_mode();
		json.text("explore_lens", l == explore::lens::changes        ? "changes"
		                          : l == explore::lens::dependencies ? "dependencies"
		                          : l == explore::lens::hotspots     ? "hotspots"
		                          : l == explore::lens::trends       ? "trends"
		                                                             : "map");
		json.text("explore_color", c == explore::color_mode::heat       ? "heat"
		                           : c == explore::color_mode::health   ? "health"
		                           : c == explore::color_mode::git      ? "git"
		                           : c == explore::color_mode::findings ? "findings"
		                                                                : "language");
		if (const auto folder = _explore_view->zoom_folder(); !folder.empty()) json.text("explore_folder", folder);
	}
	if (const auto* code_view = dynamic_cast<const code_edit_view*>(_doc_view.get()))
	{
		if (const auto scope = code_view->current_sticky_scope(); !scope.empty()) json.text("sticky_scope", scope);
	}

	auto text = document.empty() ? std::string("No document from a file") : std::format("{} as {}", document, view);
	if (modified) text += ", with unsaved edits";
	text += std::format("; the {}; the keyboard in the {}",
	                    is_search(mode) ? "search panel" : (_changes_panel ? "review queue" : "folder browser"),
	                    keyboard);
	if (_review) text += std::format("; {} files left to review since {}", left, baseline_label());
	if (!_message_bar_text.empty()) text += std::format("\nMessage: {}", _message_bar_text);
	return text;
}

core::mcp::server_info app_state::agent_info()
{
	return {.name = "rethinkify",
	        .version = RETHINKIFY_VERSION,
	        .instructions =
	            "Rethinkify is a fast native code navigator and reviewer for changes an AI agent made, across "
	            "C/C++, Rust, C#, TypeScript/JS and Python workspaces. Use open, document_read, document_edit, "
	            "search_files, symbols, references, explore_info, code_quality, change_briefing, review, projects, "
	            "git_status and command_list/command_run to read the review queue and its findings, the codebase "
	            "map, blast radius, Cognitive Complexity, cycles, Code Health and trends."};
}

std::vector<std::pair<std::string, std::string>> app_state::agent_help()
{
	return {
		{"overview",
	     "Using Rethinkify over MCP:\n"
	     "- open opens a file (with optional 1-based line and column) or opens a directory as the workspace.\n"
	     "- document_read reads lines of the active document along with caret position, selection and view mode.\n"
	     "- document_edit replaces a 1-based line range (or the whole buffer) through undo, optionally saving to "
	     "disk or a new save_as path (requires write).\n"
	     "- search_files runs trigram-accelerated workspace text search.\n"
	     "- symbols lists polyglot declarations with end_line, line count, Cognitive Complexity and nesting "
	     "(supports sort=default|complexity|size in file or workspace scope).\n"
	     "- references finds exact lexical references across all indexed sources in O(hits) time.\n"
	     "- explore_info opens/switches Explore lenses (map, changes, dependencies, hotspots, trends), color modes "
	     "(language, heat, health, git, findings), and dependency views (includes, file, repos, targets, dsm).\n"
	     "- code_quality audits any clean or dirty codebase (or one file via path=...) for Code Health, exact "
	     "Tarjan dependency cycles, Lakos NCCD, top complex functions, Complexity x Churn hotspots, coupling "
	     "(Ca/Ce/Instability), duplicate blocks and git temporal co-change couples.\n"
	     "- change_briefing returns the impact of the changes since the checkpoint: blast radius, missing tests, "
	     "cycles touched.\n"
	     "- review lists the review queue - every file changed since the checkpoint, or HEAD - with what the "
	     "review found in each (weakened tests, swallowed errors, complexity added, copies, new dependencies), "
	     "and the notes; action=checkpoint sets a checkpoint, action=note adds a note, action=prompt returns the "
	     "prompt Copy as Prompt makes.\n"
	     "- projects lists the projects the folder holds and the commands that run, build and test each.\n"
	     "- git_status lists discovered repositories, branches and working-tree changes.\n"
	     "- command_run runs any navigation, review or edit command; a project's console needs the launch tier."},
	};
}

void app_state::add_agent_tools(ui::agent_host& host)
{
	add_document_mcp_tools(host);
	add_navigation_mcp_tools(host);
	add_workspace_mcp_tools(host);
	add_explore_mcp_tools(host);
	add_quality_mcp_tools(host);
}

void app_state::add_document_mcp_tools(ui::agent_host& host)
{
	const auto view_result = [this](const bool settled = true)
	{
		core::json::writer json;
		json.object();
		auto text = agent_view(json, 20);
		json.boolean("settled", settled).end_object();
		return core::mcp::structured_result(std::move(text), json.str());
	};

	{
		core::mcp::tool t;
		t.name = "open";
		t.title = "Open a file or workspace folder";
		t.description =
			"Opens a file (optionally jumping to a 1-based line and column) or opens a directory as the workspace "
			"folder, waiting for loading/indexing to settle, and returns the updated window state.";
		t.input_schema =
			R"json({"type":"object","properties":{"path":{"type":"string","minLength":1,"description":"Full path of a file or workspace folder"},"line":{"type":"integer","minimum":1,"description":"Optional 1-based line number to jump to"},"column":{"type":"integer","minimum":1,"description":"Optional 1-based column number to jump to"},"wait_s":{"type":"number","minimum":0,"maximum":60,"description":"Max seconds to wait for load/index (default 15)"}},"required":["path"],"additionalProperties":false})json";
		t.annotations.read_only = true;
		t.handler = [this, &host, view_result](const core::mcp::call_ptr& call)
		{
			if (host.refused_while_modal(call)) return;
			const auto raw = call->text("path");
			const core::file_path path(raw);
			if (platform::is_directory(path))
			{
				if (!open_folder(path))
					return call->finish(core::mcp::tool_result::error(std::format("Could not open folder {}", raw)));
			}
			else if (platform::exists(path))
			{
				const int line = call->has("line") ? static_cast<int>(*call->number("line")) - 1 : -1;
				const int col = call->has("column") ? static_cast<int>(*call->number("column")) - 1 : -1;
				open_location(path, line, col);
			}
			else
			{
				return call->finish(core::mcp::tool_result::error(std::format("No file or folder at {}", raw)));
			}

			host.answer_when(call, "open", [&host] { return host.settled(); }, 0.15,
			                 call->number("wait_s").value_or(15.0), false, view_result);
		};
		host.add(std::move(t), ui::agent_tier::read, true);
	}

	{
		core::mcp::tool t;
		t.name = "document_read";
		t.title = "Read the active document";
		t.description =
			"Reads lines from the currently open document (1-based start_line and line_count), along with total line "
			"count, modified/read_only flags, caret position, selection and view mode.";
		t.input_schema =
			R"json({"type":"object","properties":{"start_line":{"type":"integer","minimum":1,"description":"1-based first line to read (default 1)"},"line_count":{"type":"integer","minimum":1,"maximum":2000,"description":"Maximum lines to return (default 200)"}},"additionalProperties":false})json";
		t.annotations.read_only = true;
		t.annotations.idempotent = true;
		t.handler = [this](const core::mcp::call_ptr& call)
		{
			const auto d = doc();
			if (!d) return call->finish(core::mcp::tool_result::error("No document is open."));
			const int total = static_cast<int>(d->size());
			const int start = std::clamp(static_cast<int>(call->number("start_line").value_or(1)), 1,
			                             std::max(1, total));
			const int count = static_cast<int>(call->number("line_count").value_or(200));
			const int end = std::min(total, start + count - 1);

			std::string body;
			for (int i = start - 1; i < end; ++i)
			{
				if (i > start - 1) body += '\n';
				body += (*d)[i].view();
			}

			const auto item = active_item();
			const auto path = item ? item->path.str() : std::string{};
			const auto cursor = d->cursor_pos();
			const auto sel = d->selection();

			core::json::writer json;
			json.object()
				.text("path", path)
				.integer("total_lines", total)
				.integer("start_line", start)
				.integer("end_line", end)
				.boolean("modified", d->is_modified())
				.boolean("read_only", d->is_read_only());
			json.key("cursor").object().integer("line", cursor.y + 1).integer("column", cursor.x + 1).end_object();
			if (d->has_selection())
			{
				json.key("selection")
					.object()
					.integer("start_line", sel.start.y + 1)
					.integer("start_column", sel.start.x + 1)
					.integer("end_line", sel.end.y + 1)
					.integer("end_column", sel.end.x + 1)
					.end_object();
			}
			json.text("text", body).end_object();

			const auto header = std::format("{} (lines {}-{} of {}{}):\n{}", path.empty() ? "(untitled)" : path, start,
			                                end, total, d->is_modified() ? ", modified" : "", body);
			call->finish(core::mcp::structured_result(header, json.str()));
		};
		host.add(std::move(t), ui::agent_tier::read, true);
	}

	{
		core::mcp::tool t;
		t.name = "document_edit";
		t.title = "Edit the active document";
		t.description =
			"Replaces a 1-based inclusive line range (start_line..end_line, or inserts before start_line when "
			"end_line = start_line - 1) or replaces the whole document when no range is given, through Rethinkify's "
			"undo stack. Optionally saves the document (save=true) or saves to a new full path (save_as).";
		t.input_schema =
			R"json({"type":"object","properties":{"text":{"type":"string","description":"Replacement text"},"start_line":{"type":"integer","minimum":1,"description":"1-based first line to replace (omit with end_line to replace whole document)"},"end_line":{"type":"integer","minimum":0,"description":"1-based last line to replace inclusive (start_line - 1 inserts before start_line)"},"save":{"type":"boolean","description":"Save the document to its current path after editing"},"save_as":{"type":"string","description":"Save the document to this full path after editing"}},"required":["text"],"additionalProperties":false})json";
		t.annotations.destructive = true;
		t.handler = [this, &host](const core::mcp::call_ptr& call)
		{
			if (host.refused_while_modal(call)) return;
			const auto d = doc();
			if (!d) return call->finish(core::mcp::tool_result::error("No document is open."));
			if (d->is_read_only())
				return call->finish(core::mcp::tool_result::error("The active document is read-only."));

			const auto replacement = call->text("text");
			const int total = static_cast<int>(d->size());
			text_selection range = d->all();

			if (call->has("start_line") || call->has("end_line"))
			{
				const int start_1 = static_cast<int>(call->number("start_line").value_or(1));
				const int end_1 = static_cast<int>(call->number("end_line").value_or(start_1));
				if (start_1 < 1 || start_1 > total + 1 || end_1 < start_1 - 1 || end_1 > total)
				{
					return call->finish(core::mcp::tool_result::error(
						std::format("Line range {}..{} is out of bounds for {} lines.", start_1, end_1, total)));
				}
				if (end_1 == start_1 - 1)
				{
					if (start_1 <= total) range = {text_location(0, start_1 - 1), text_location(0, start_1 - 1)};
					else range = {d->end(), d->end()};
				}
				else
				{
					const int s = start_1 - 1;
					const int e = end_1 - 1;
					const int end_len = static_cast<int>((*d)[e].view().size());
					range = {text_location(0, s), text_location(end_len, e)};
				}
			}

			{
				undo_group ug(d);
				d->replace_text(ug, range, replacement);
			}
			invalidate(invalid::doc | invalid::files_layout | invalid::app_title);

			bool saved = false;
			const auto save_as = call->text("save_as");
			if (!save_as.empty())
			{
				saved = save_active_doc(core::file_path(save_as));
				if (!saved)
					return call->finish(core::mcp::tool_result::error(std::format("Could not save to {}", save_as)));
				invalidate(invalid::files_layout | invalid::app_title);
			}
			else if (call->flag("save", false))
			{
				const auto item = active_item();
				if (!item || !item->path.is_save_valid())
					return call->finish(
						core::mcp::tool_result::error("Document has no path on disk: pass save_as instead."));
				saved = save_active_doc(item->path);
				if (!saved)
					return call->finish(
						core::mcp::tool_result::error(std::format("Could not save {}", item->path.str())));
				invalidate(invalid::files_layout | invalid::app_title);
			}

			core::json::writer json;
			json.object()
				.integer("total_lines", static_cast<int64_t>(d->size()))
				.boolean("modified", d->is_modified())
				.boolean("saved", saved);
			if (const auto item = active_item()) json.text("path", item->path.str());
			json.end_object();
			call->finish(
				core::mcp::structured_result(std::format("Edited document ({} lines{}{}).", d->size(),
			                                             d->is_modified() ? ", modified" : "", saved ? ", saved" : ""),
			                                 json.str()));
		};
		host.add(std::move(t), ui::agent_tier::write, true);
	}
}

void app_state::add_navigation_mcp_tools(ui::agent_host& host)
{
	{
		core::mcp::tool t;
		t.name = "search_files";
		t.title = "Search text in workspace files";
		t.description =
			"Searches across all indexed files in the open workspace folder using Rethinkify's search worker and "
			"returns matching files, 1-based line numbers, columns and matching line text.";
		t.input_schema =
			R"json({"type":"object","properties":{"query":{"type":"string","minLength":1,"description":"Text to search for"},"limit":{"type":"integer","minimum":1,"maximum":1000,"description":"Maximum matches to return (default 100)"},"wait_s":{"type":"number","minimum":0,"maximum":60,"description":"Max seconds to wait for search (default 15)"}},"required":["query"],"additionalProperties":false})json";
		t.annotations.read_only = true;
		t.handler = [this, &host](const core::mcp::call_ptr& call)
		{
			if (host.refused_while_modal(call)) return;
			const auto query = call->text("query");
			const size_t limit = static_cast<size_t>(call->number("limit").value_or(100));
			search_in_files(query);
			// Start immediately rather than waiting out the interactive typing debounce.
			run_pending_search();

			auto done = [this]
			{
				return _indexing == 0 && _search_due_ms == 0 && _search_shown == _search_generation->load();
			};
			host.answer_when(call, "search_files", std::move(done), 0.05, call->number("wait_s").value_or(15.0), false,
			                 [this, query, limit](const bool settled)
			{
				struct hit
				{
					std::string file;
					int line;
					int col;
					std::string text;
				};
				std::vector<hit> hits;
				size_t total_hits = 0;
				const std::function<void(const std::vector<index_item_ptr>&)> walk =
					[&](const std::vector<index_item_ptr>& items)
				{
					for (const auto& item : items)
					{
						if (item->is_folder)
						{
							walk(item->children);
							continue;
						}
						for (const auto& r : item->search_results)
						{
							++total_hits;
							if (hits.size() < limit)
								hits.push_back(
									{item->path.str(), r.line_number + 1, r.line_match_pos + 1, r.line_text});
						}
					}
				};
				if (const auto root = root_item()) walk(root->children);

				core::json::writer json;
				json.object()
					.text("query", query)
					.boolean("settled", settled)
					.integer("total", static_cast<int64_t>(total_hits))
					.key("matches")
					.array();
				std::string text = std::format("{} matches for '{}' (showing {}):", total_hits, query, hits.size());
				for (const auto& h : hits)
				{
					json.object()
						.text("file", h.file)
						.integer("line", h.line)
						.integer("column", h.col)
						.text("text", h.text)
						.end_object();
					text += std::format("\n  {}:{}: {}", h.file, h.line, h.text);
				}
				json.end_array().end_object();
				return core::mcp::structured_result(std::move(text), json.str());
			});
		};
		host.add(std::move(t), ui::agent_tier::read, true);
	}

	{
		core::mcp::tool t;
		t.name = "symbols";
		t.title = "List polyglot code or Markdown symbols with complexity metrics";
		t.description =
			"Lists declarations in the active file (scope=file) or across the whole workspace (scope=workspace), "
			"including 1-based line, end_line, lines, Cognitive Complexity and max nesting. Optionally filter by "
			"query and sort by 'default', 'complexity', or 'size'.";
		t.input_schema =
			R"json({"type":"object","properties":{"scope":{"type":"string","enum":["file","workspace"],"description":"file (default) or workspace"},"query":{"type":"string","description":"Optional case-insensitive substring filter on symbol name or scope"},"sort":{"type":"string","enum":["default","complexity","size"],"description":"Sort order: default (file line / relevance), complexity (highest Cognitive Complexity first), or size (longest span first)"},"limit":{"type":"integer","minimum":1,"maximum":1000,"description":"Maximum symbols to return (default 100)"}},"additionalProperties":false})json";
		t.annotations.read_only = true;
		t.annotations.idempotent = true;
		t.handler = [this](const core::mcp::call_ptr& call)
		{
			const auto scope = call->text("scope", "file");
			const auto query = call->text("query");
			const auto sort_mode = call->text("sort", "default");
			const size_t limit = static_cast<size_t>(call->number("limit").value_or(100));

			core::json::writer json;
			json.object().text("scope", scope).key("symbols").array();
			size_t shown = 0;
			size_t total = 0;
			std::string lines;

			const auto matches = [&query](const std::string_view name, const std::string_view sym_scope)
			{
				return query.empty() || core::ifind(name, query) != std::string_view::npos ||
				       core::ifind(sym_scope, query) != std::string_view::npos;
			};

			if (scope == "workspace")
			{
				if (_cpp_index)
				{
					struct ranked_sym
					{
						int rank = 3; // 0=exact name, 1=prefix name, 2=substring name, 3=scope match
						uint32_t file_id = 0;
						cpp::symbol sym;
					};
					std::vector<ranked_sym> found;
					_cpp_index->for_each_file([&](const uint32_t file_id, const std::span<const cpp::symbol> syms)
					{
						for (const auto& s : syms)
						{
							const auto name = _cpp_index->name_of(s);
							const auto sym_scope = _cpp_index->scope_of(s);
							if (!matches(name, sym_scope)) continue;
							if (sort_mode == "complexity" && s.complexity == 0) continue;
							++total;
							int rank = 3;
							if (query.empty() || core::icmp(name, query) == 0) rank = 0;
							else if (name.size() >= query.size() &&
							         core::icmp(name.substr(0, query.size()), query) == 0)
								rank = 1;
							else if (core::ifind(name, query) != std::string_view::npos) rank = 2;
							if (sort_mode != "default" || rank == 0 || found.size() < limit * 8)
								found.push_back({rank, file_id, s});
						}
					});
					if (sort_mode == "complexity")
					{
						std::ranges::stable_sort(found, [](const ranked_sym& a, const ranked_sym& b)
						{
							if (a.sym.complexity != b.sym.complexity) return a.sym.complexity > b.sym.complexity;
							return a.sym.max_nesting > b.sym.max_nesting;
						});
					}
					else if (sort_mode == "size")
					{
						std::ranges::stable_sort(found, [](const ranked_sym& a, const ranked_sym& b)
						{
							const uint32_t al = a.sym.end_line >= a.sym.line ? a.sym.end_line - a.sym.line + 1 : 1;
							const uint32_t bl = b.sym.end_line >= b.sym.line ? b.sym.end_line - b.sym.line + 1 : 1;
							return al > bl;
						});
					}
					else
					{
						std::ranges::stable_sort(found, [](const ranked_sym& a, const ranked_sym& b)
						{
							if (a.rank != b.rank) return a.rank < b.rank;
							const bool adef = (a.sym.flags & cpp::symbol_flag::definition) != 0;
							const bool bdef = (b.sym.flags & cpp::symbol_flag::definition) != 0;
							return adef > bdef;
						});
					}
					for (const auto& rs : found)
					{
						if (shown >= limit) break;
						++shown;
						const auto name = _cpp_index->name_of(rs.sym);
						const auto sym_scope = _cpp_index->scope_of(rs.sym);
						const auto path = _cpp_index->file_path(rs.file_id);
						const auto kind = cpp::to_string(rs.sym.kind);
						const uint32_t end_ln = std::max(rs.sym.line, rs.sym.end_line);
						const uint32_t span_lines = end_ln - rs.sym.line + 1;
						json.object()
							.text("name", name)
							.text("scope", sym_scope)
							.text("kind", kind)
							.text("file", path)
							.integer("line", static_cast<int64_t>(rs.sym.line) + 1)
							.integer("end_line", static_cast<int64_t>(end_ln) + 1)
							.integer("lines", static_cast<int64_t>(span_lines))
							.integer("column", static_cast<int64_t>(rs.sym.column) + 1)
							.integer("complexity", rs.sym.complexity)
							.integer("max_nesting", rs.sym.max_nesting)
							.end_object();
						lines += std::format("\n  {} {}{}{} ({}:{}-{}, {}L, cx={}, nest={})", kind, sym_scope,
						                     sym_scope.empty() ? "" : "::", name, path, rs.sym.line + 1, end_ln + 1,
						                     span_lines, rs.sym.complexity, rs.sym.max_nesting);
					}
				}
			}
			else
			{
				const auto path = active_item() ? active_item()->path.str() : std::string{};
				auto syms = document_symbols();
				if (sort_mode == "complexity")
				{
					std::ranges::stable_sort(syms, [](const quick_open::symbol_entry& a,
					                                  const quick_open::symbol_entry& b)
					{
						if (a.complexity != b.complexity) return a.complexity > b.complexity;
						return a.max_nesting > b.max_nesting;
					});
				}
				else if (sort_mode == "size")
				{
					std::ranges::stable_sort(syms, [](const quick_open::symbol_entry& a,
					                                  const quick_open::symbol_entry& b)
					{
						const int al = std::max(1, a.end_line - a.line + 1);
						const int bl = std::max(1, b.end_line - b.line + 1);
						return al > bl;
					});
				}
				for (const auto& s : syms)
				{
					if (!matches(s.name, s.scope)) continue;
					++total;
					if (shown >= limit) continue;
					++shown;
					const int end_ln = std::max(s.line, s.end_line);
					const int span_lines = end_ln - s.line + 1;
					json.object()
						.text("name", s.name)
						.text("scope", s.scope)
						.text("kind", s.kind)
						.text("file", path)
						.integer("line", s.line + 1)
						.integer("end_line", end_ln + 1)
						.integer("lines", span_lines)
						.integer("column", s.column + 1)
						.integer("complexity", s.complexity)
						.integer("max_nesting", s.max_nesting)
						.end_object();
					lines += std::format("\n  {} {}{}{} (lines {}-{}, {}L, cx={}, nest={})", s.kind, s.scope,
					                     s.scope.empty() ? "" : "::", s.name, s.line + 1, end_ln + 1, span_lines,
					                     s.complexity, s.max_nesting);
				}
			}

			json.end_array().integer("total", static_cast<int64_t>(total)).end_object();
			call->finish(
				core::mcp::structured_result(std::format("{} {} symbols (showing {}):{}", total, scope, shown, lines),
			                                 json.str()));
		};
		host.add(std::move(t), ui::agent_tier::read, true);
	}

	{
		core::mcp::tool t;
		t.name = "references";
		t.title = "Find lexical C/C++ references across workspace";
		t.description =
			"Finds lexical identifier references (skipping comments and string literals) for a C/C++ symbol across "
			"the workspace, annotated with each match's enclosing symbol and ranked by active file and repository.";
		t.input_schema =
			R"json({"type":"object","properties":{"symbol":{"type":"string","minLength":1,"description":"C/C++ identifier name to find references for"},"limit":{"type":"integer","minimum":1,"maximum":500,"description":"Maximum matches to return (default 100)"}},"required":["symbol"],"additionalProperties":false})json";
		t.annotations.read_only = true;
		t.annotations.idempotent = true;
		t.handler = [this](const core::mcp::call_ptr& call)
		{
			const auto sym = call->text("symbol");
			const size_t limit = static_cast<size_t>(call->number("limit").value_or(100));
			const auto active = active_item();
			const auto active_path = active ? active->path : core::file_path{};
			const auto repo_idx = workspace::repository_of(_repos, active_path);
			const auto active_repo = repo_idx >= 0 ? _repos[static_cast<size_t>(repo_idx)].path : core::file_path{};

			const bool use_fast = _reverse_index != nullptr && sym.size() >= 2;
			std::vector<cpp::reference_file_input> inputs;
			const auto collect = [&](const auto& self, const index_item_ptr& n) -> void
			{
				if (!n || n->is_deleted) return;
				if (n->is_folder)
				{
					for (const auto& c : n->children) self(self, c);
					return;
				}
				if (!is_indexable_source(n->path.str())) return;
				if (use_fast && (!n->doc || n->doc->is_truncated())) return;
				cpp::reference_file_input inp;
				inp.path = n->path;
				inp.rank = n->path == active_path
				               ? 0
				               : (!active_repo.is_empty() && workspace::contains(active_repo, n->path) ? 1 : 2);
				if (n->doc && !n->doc->is_truncated())
				{
					for (const auto& l : snapshot_document_lines(*n->doc))
					{
						inp.open_text += l;
						inp.open_text += '\n';
					}
				}
				inputs.push_back(std::move(inp));
			};
			if (root_item()) collect(collect, root_item());

			auto index_snap = _cpp_index;
			auto rev_snap = _reverse_index;
			in_background(
				[sym, inputs = std::move(inputs), index_snap = std::move(index_snap), rev_snap = std::move(rev_snap),
			     active_path, active_repo, use_fast]() mutable
			{
				if (use_fast)
					return cpp::find_references_fast(sym, rev_snap, std::move(inputs), active_path, active_repo,
					                                 index_snap);
				return cpp::find_references(sym, std::move(inputs), index_snap, nullptr);
			},
				[call, limit](const cpp::reference_results& res)
			{
				core::json::writer json;
				json.object()
					.text("symbol", res.symbol_name)
					.integer("total", static_cast<int64_t>(res.matches.size()))
					.boolean("limit_reached", res.limit_reached)
					.key("matches")
					.array();
				const auto shown = std::min(limit, res.matches.size());
				std::string text = std::format("{} references to '{}' (showing {}):", res.matches.size(),
				                               res.symbol_name, shown);
				for (size_t i = 0; i < shown; ++i)
				{
					const auto& m = res.matches[i];
					json.object()
						.text("file", m.file.str())
						.integer("line", m.line + 1)
						.integer("column", m.column + 1)
						.text("enclosing", m.enclosing_symbol)
						.text("text", m.line_text)
						.end_object();
					text += std::format("\n  {}:{} [{}] {}", m.file.str(), m.line + 1, m.enclosing_symbol, m.line_text);
				}
				json.end_array().end_object();
				call->finish(core::mcp::structured_result(std::move(text), json.str()));
			});
		};
		host.add(std::move(t), ui::agent_tier::read, true);
	}
}

void app_state::add_workspace_mcp_tools(ui::agent_host& host)
{
	{
		core::mcp::tool t;
		t.name = "git_status";
		t.title = "Read workspace git status";
		t.description =
			"Returns Rethinkify's read-only git status for every repository in the open workspace (branch, upstream, "
			"ahead/behind, modified and untracked files with line counts). Pass refresh=true to re-query git.";
		t.input_schema =
			R"json({"type":"object","properties":{"refresh":{"type":"boolean","description":"Re-run read-only git status before answering"}},"additionalProperties":false})json";
		t.annotations.read_only = true;
		t.handler = [this, &host](const core::mcp::call_ptr& call)
		{
			if (call->flag("refresh", false)) refresh_git();
			auto ready = [this]
			{
				return !_git || !_git->busy();
			};
			host.answer_when(call, "git_status", std::move(ready), 0.0, 15.0, false, [this](bool)
			{
				core::json::writer json;
				json.object().key("repositories").array();
				std::string text = std::format("{} repositories:", _repos.size());
				for (const auto& r : _repos)
				{
					json.object()
						.text("name", r.name)
						.text("path", r.path.str())
						.boolean("git", r.git)
						.boolean("status_known", r.status_known);
					if (r.status_known)
					{
						json.text("branch", r.status.branch)
							.text("upstream", r.status.upstream)
							.integer("ahead", r.status.ahead)
							.integer("behind", r.status.behind)
							.integer("changed", r.status.changed)
							.integer("untracked", r.status.untracked)
							.key("files")
							.array();
						for (const auto& f : r.status.files)
						{
							json.object()
								.text("path", f.path)
								.text("code", std::string(1, f.code))
								.integer("added", f.added)
								.integer("removed", f.removed)
								.end_object();
						}
						json.end_array();
						text += std::format("\n  {} ({}): {} changed, {} untracked", r.name, r.status.branch,
						                    r.status.changed, r.status.untracked);
					}
					else
					{
						text += std::format("\n  {}: no git status", r.name);
					}
					json.end_object();
				}
				json.end_array().end_object();
				return core::mcp::structured_result(std::move(text), json.str());
			});
		};
		host.add(std::move(t), ui::agent_tier::read, true);
	}

	{
		core::mcp::tool t;
		t.name = "review";
		t.title = "Read the review queue, set a checkpoint, add notes, or make the prompt";
		t.description =
			"The review of everything changed since the checkpoint (or HEAD before one is set): each file with its "
			"group (needs_eyes, skim, reviewed), line counts, complexity added, the functions it changed and what "
			"the review found - weakened or skipped tests, swallowed errors, suppressions, stubs, secrets, copies, "
			"unresolved includes, untested changes, new dependencies - and the notes written for the agent. "
			"action=checkpoint marks everything reviewed and reads later changes against what is on disk now; "
			"action=clear_checkpoint goes back to HEAD; action=mark_reviewed marks path reviewed; action=note adds "
			"a note (path, 1-based line, text); action=prompt returns the prompt Copy as Prompt makes.";
		t.input_schema =
			R"json({"type":"object","properties":{"action":{"type":"string","enum":["list","checkpoint","clear_checkpoint","mark_reviewed","note","prompt"],"description":"What to do (default list)"},"path":{"type":"string","description":"A file, for mark_reviewed and note"},"line":{"type":"integer","minimum":1,"description":"1-based line, for note"},"text":{"type":"string","description":"The note, for note"},"refresh":{"type":"boolean","description":"Read the changes again before answering"}},"additionalProperties":false})json";
		t.annotations.read_only = true;
		t.handler = [this, &host](const core::mcp::call_ptr& call)
		{
			const auto action = call->text("action", "list");
			if (action == "checkpoint") set_checkpoint();
			else if (action == "clear_checkpoint") clear_checkpoint();
			else if (action == "mark_reviewed")
			{
				const core::file_path path{call->text("path")};
				if (!review_entry(path))
					return call->finish(core::mcp::tool_result::error("path is not a file in the review."));
				if (!is_file_reviewed(path)) toggle_file_reviewed(path);
			}
			else if (action == "note")
			{
				const core::file_path path{call->text("path")};
				const auto text = call->text("text");
				const auto line = static_cast<int>(call->number("line").value_or(0)) - 1;
				if (path.is_empty() || text.empty())
					return call->finish(core::mcp::tool_result::error("note needs a path and its text."));
				std::string context;
				if (const auto item = find_item_recursively(root_item(), path);
				    item && item->doc && line >= 0 && line < static_cast<int>(item->doc->size()))
					(*item->doc)[line].render(context);
				auto rel = path.str();
				if (root_item() && workspace::contains(root_item()->path, path))
					rel = rel.substr(std::min(rel.size(), root_item()->path.str().size() + 1));
				std::ranges::replace(rel, '\\', '/');
				_notes.push_back({path, rel, line, std::string(text), context});
				invalidate(invalid::changes_populate);
			}
			// Read again from git's status, which a change on disk the watcher has not yet settled may not be in
			if (call->flag("refresh", false))
			{
				refresh_git();
				if (!_git || !_git->busy()) rebuild_review();
			}
			else if (!_review && !_review_building && _review_due_ms == 0) rebuild_review();

			auto ready = [this]
			{
				return !_review_building && _review_due_ms == 0 && !_checkpoint_pending && (!_git || !_git->busy());
			};
			host.answer_when(call, "review", std::move(ready), 0.0, 30.0, false, [this, action](bool)
			{
				const auto reviewed = [this](const review::file_entry& f)
				{
					return is_file_reviewed(f.path);
				};
				if (action == "prompt")
				{
					const review::model empty;
					auto prompt = review::make_prompt(_notes, _review ? *_review : empty, baseline_label(), reviewed);
					core::json::writer json;
					json.object().text("prompt", prompt).end_object();
					return core::mcp::structured_result(std::move(prompt), json.str());
				}

				core::json::writer json;
				json.object()
					.text("baseline", baseline_label())
					.boolean("since_checkpoint", _checkpoint.has_value())
					.key("files")
					.array();
				int left = 0;
				std::string text;
				if (_review)
				{
					for (const auto& f : _review->files)
					{
						const auto is_reviewed = reviewed(f);
						if (!is_reviewed) ++left;
						const auto group = f.group_for(is_reviewed);
						json.object()
							.text("path", f.path.str())
							.text("rel_path", f.rel_path)
							.text("group", group == review::group::needs_eyes ? "needs_eyes"
						                   : group == review::group::skim     ? "skim"
						                                                      : "reviewed")
							.text("code", std::string(1, f.is_new       ? 'A'
						                                 : f.is_deleted ? 'D'
						                                                : f.code))
							.integer("added", f.report.added_lines)
							.integer("removed", f.report.removed_lines)
							.integer("complexity_delta", f.report.complexity_delta)
							.boolean("test", f.is_test)
							.boolean("binary", f.is_binary)
							.key("findings")
							.array();
						for (const auto& s : f.report.signals)
						{
							json.object()
								.text("kind", review::kind_name(s.kind))
								.text("severity", s.severity == review::level::warning   ? "warning"
							                      : s.severity == review::level::caution ? "caution"
							                                                             : "info")
								.integer("line", s.line + 1)
								.text("symbol", s.symbol)
								.text("message", s.message)
								.text("evidence", s.evidence);
							if (!s.other_path.empty())
								json.text("other_path", s.other_path).integer("other_line", s.other_line + 1);
							json.end_object();
						}
						json.end_array().key("functions").array();
						for (const auto& fn : f.report.functions)
						{
							json.object()
								.text("name", fn.name)
								.integer("line", fn.line + 1)
								.integer("old_complexity", fn.old_complexity)
								.integer("new_complexity", fn.new_complexity)
								.integer("old_lines", fn.old_lines)
								.integer("new_lines", fn.new_lines)
								.end_object();
						}
						json.end_array().end_object();
						text += std::format("\n  [{}] {} +{} \xE2\x88\x92{}", review::group_name(group), f.rel_path,
						                    f.report.added_lines, f.report.removed_lines);
						for (const auto& s : f.report.signals)
							if (s.severity != review::level::info)
								text += std::format("\n      {}{}: {}", s.line >= 0 ? ":" : "",
								                    s.line >= 0 ? std::to_string(s.line + 1) : std::string{},
								                    s.message);
					}
				}
				json.end_array().key("notes").array();
				for (const auto& n : _notes)
					json.object()
						.text("path", n.path.str())
						.integer("line", n.line + 1)
						.text("text", n.text)
						.end_object();
				json.end_array().integer("left", left).end_object();
				const auto total = _review ? _review->files.size() : size_t{0};
				return core::mcp::structured_result(
					std::format("Review since {}: {} files, {} left to review, {} notes{}", baseline_label(), total,
				                left, _notes.size(), text),
					json.str());
			});
		};
		host.add(std::move(t), ui::agent_tier::read, true);
	}

	{
		core::mcp::tool t;
		t.name = "projects";
		t.title = "List the projects the folder holds";
		t.description =
			"The projects found from the folder's manifests (dd, just, make, CMake, Cargo, .NET, Node, Python), "
			"each with its folder and the console commands that run, build and test it. command_run project_run, "
			"project_build, project_test and project_console open a console for the document's project (launch tier).";
		t.input_schema = R"json({"type":"object","properties":{},"additionalProperties":false})json";
		t.annotations.read_only = true;
		t.annotations.idempotent = true;
		t.handler = [this, &host](const core::mcp::call_ptr& call)
		{
			if (_projects.empty()) detect_projects();
			host.answer_when(call, "projects", [this] { return _indexing == 0; }, 0.0, 15.0, false, [this](bool)
			{
				const auto current = document_project();
				core::json::writer json;
				json.object().key("projects").array();
				std::string text = std::format("{} projects:", _projects.size());
				for (size_t i = 0; i < _projects.size(); ++i)
				{
					const auto& p = _projects[i];
					const auto override_it = _run_overrides.find(p.folder.str());
					const auto run = override_it != _run_overrides.end() ? override_it->second : p.run;
					json.object()
						.text("name", p.name)
						.text("kind", projects::kind_name(p.type))
						.text("folder", p.folder.str())
						.text("repository", p.repository)
						.text("detail", p.detail)
						.text("run", run)
						.text("build", p.build)
						.text("test", p.test)
						.boolean("needs_msvc", p.needs_msvc)
						.boolean("document", static_cast<int>(i) == current)
						.end_object();
					text += std::format("\n  {} ({}) in {}{}", p.name, projects::kind_name(p.type), p.folder.str(),
					                    run.empty() ? std::string{} : std::format(": {}", run));
				}
				json.end_array().end_object();
				return core::mcp::structured_result(std::move(text), json.str());
			});
		};
		host.add(std::move(t), ui::agent_tier::read, true);
	}
}

void app_state::add_explore_mcp_tools(ui::agent_host& host)
{
	{
		core::mcp::tool t;
		t.name = "explore_info";
		t.title = "Inspect or configure Code Explore and Sidebar Overview";
		t.description =
			"Returns codebase category breakdown, Explore model stats (files, symbols, commits, import edges, "
			"Code Health three ways, Lakos NCCD, Tarjan cycles, DSM, hotspots, change blast radius) and optionally "
			"switches Explore open/closed, lens, color mode, dependency scope, or sidebar category filter.";
		t.input_schema =
			R"json({"type":"object","properties":{"open":{"type":"boolean","description":"Open or close Explore mode (F4)"},"lens":{"type":"string","enum":["map","changes","dependencies","hotspots","trends"],"description":"Switch Explore lens"},"color":{"type":"string","enum":["language","heat","health","git","findings"],"description":"Switch Map color mode"},"dep_scope":{"type":"string","enum":["includes","file","repos","targets","dsm"],"description":"Switch Dependencies graph or DSM matrix scope"},"changes_as_map":{"type":"boolean","description":"In Changes lens, show Change-Lit Map instead of Causal Impact Graph"},"filter_category":{"type":"string","enum":["clear","cpp_source","cpp_header","rust","csharp","typescript","build","docs","scripts","data","other"],"description":"Filter sidebar file list by code category or clear"}},"additionalProperties":false})json";
		t.annotations.read_only = true;
		t.handler = [this, &host](const core::mcp::call_ptr& call)
		{
			if (call->has("open") && call->flag("open", false) != _explore_shown) toggle_explore();
			if (call->has("lens"))
			{
				make_explore_view();
				const auto l = call->text("lens");
				if (l == "changes") _explore_view->set_lens(explore::lens::changes);
				else if (l == "dependencies") _explore_view->set_lens(explore::lens::dependencies);
				else if (l == "hotspots") _explore_view->set_lens(explore::lens::hotspots);
				else if (l == "trends") _explore_view->set_lens(explore::lens::trends);
				else _explore_view->set_lens(explore::lens::map);
			}
			if (call->has("color"))
			{
				make_explore_view();
				const auto c = call->text("color");
				if (c == "heat") _explore_view->set_color_mode(explore::color_mode::heat);
				else if (c == "health") _explore_view->set_color_mode(explore::color_mode::health);
				else if (c == "git") _explore_view->set_color_mode(explore::color_mode::git);
				else if (c == "findings") _explore_view->set_color_mode(explore::color_mode::findings);
				else _explore_view->set_color_mode(explore::color_mode::language);
			}
			if (call->has("dep_scope"))
			{
				make_explore_view();
				const auto s = call->text("dep_scope");
				if (s == "repos") _explore_view->set_dep_scope(explore::dep_scope::repos);
				else if (s == "targets") _explore_view->set_dep_scope(explore::dep_scope::targets);
				else if (s == "file") _explore_view->set_dep_scope(explore::dep_scope::active_file);
				else if (s == "dsm") _explore_view->set_dep_scope(explore::dep_scope::dsm);
				else _explore_view->set_dep_scope(explore::dep_scope::includes);
			}
			if (call->has("changes_as_map"))
			{
				make_explore_view();
				_explore_view->set_changes_as_map(call->flag("changes_as_map", false));
			}
			if (call->has("filter_category") && _files_view)
			{
				const auto fc = call->text("filter_category");
				if (fc == "clear") _files_view->clear_filter();
				else
				{
					auto f = _files_view->filter();
					if (fc == "cpp_source") f.file_category = code::category::cpp_source;
					else if (fc == "cpp_header") f.file_category = code::category::cpp_header;
					else if (fc == "rust") f.file_category = code::category::rust;
					else if (fc == "csharp") f.file_category = code::category::csharp;
					else if (fc == "typescript") f.file_category = code::category::typescript;
					else if (fc == "build") f.file_category = code::category::build;
					else if (fc == "docs") f.file_category = code::category::docs;
					else if (fc == "scripts") f.file_category = code::category::scripts;
					else if (fc == "data") f.file_category = code::category::data;
					else f.file_category = code::category::other;
					_files_view->set_filter(std::move(f));
				}
			}

			auto answer = [this](const bool /*settled*/ = true)
			{
				refresh_sidebar_overview();
				const auto stats = code::collect_workspace_stats(root_item());
				const auto em = _explore_view && _explore_view->model() ? _explore_view->model()
				                                                        : _latest_explore_model;

				core::json::writer json;
				json.object()
					.boolean("explore_open", _explore_shown)
					.boolean("sidebar_overview", _sidebar_overview_visible)
					.text("sidebar_filter", _files_view ? _files_view->filter().describe() : std::string{})
					.integer("total_files", stats.total_files)
					.integer("total_bytes", static_cast<int64_t>(stats.total_bytes));

				json.key("categories").array();
				for (size_t i = 0; i < code::category_count; ++i)
				{
					if (stats.categories[i].files == 0) continue;
					json.object()
						.text("name", code::category_name(static_cast<code::category>(i)))
						.integer("files", stats.categories[i].files)
						.integer("bytes", static_cast<int64_t>(stats.categories[i].bytes))
						.end_object();
				}
				json.end_array();

				if (em)
				{
					const auto lens_id = _explore_view ? _explore_view->active_lens() : explore::lens::map;
					const auto scope_id = _explore_view ? _explore_view->active_dep_scope()
					                                    : explore::dep_scope::includes;
					const auto& active_graph = lens_id == explore::lens::changes ? em->changes.impact_graph
					                                                             : em->graph_for(scope_id);
					const std::string_view lens_str = lens_id == explore::lens::changes        ? "changes"
					                                  : lens_id == explore::lens::dependencies ? "dependencies"
					                                  : lens_id == explore::lens::hotspots     ? "hotspots"
					                                  : lens_id == explore::lens::trends       ? "trends"
					                                                                           : "map";
					const std::string_view scope_str = scope_id == explore::dep_scope::repos         ? "repos"
					                                   : scope_id == explore::dep_scope::targets     ? "targets"
					                                   : scope_id == explore::dep_scope::active_file ? "file"
					                                   : scope_id == explore::dep_scope::dsm         ? "dsm"
					                                                                                 : "includes";
					json.text("lens", lens_str)
						.text("dep_scope", scope_str)
						.integer("graph_nodes", static_cast<int64_t>(active_graph.nodes.size()))
						.integer("graph_edges", static_cast<int64_t>(active_graph.edges.size()))
						.integer("dsm_nodes", static_cast<int64_t>(em->dsm.nodes.size()))
						.integer("dsm_cycle_cells", static_cast<int64_t>(em->dsm.cycle_cells))
						.number("nccd", em->nccd)
						.integer("cycle_count", static_cast<int64_t>(em->cycle_count))
						.number("avg_health", em->avg_health)
						.number("line_weighted_health", em->line_weighted_health)
						.number("hotspot_health", em->hotspot_health)
						.integer("changed_files", static_cast<int64_t>(em->changes.total_changed_files))
						.integer("blast_radius_files", static_cast<int64_t>(em->changes.blast_radius_files.size()))
						.integer("explore_files", static_cast<int64_t>(em->files.size()))
						.integer("explore_symbols", em->total_symbols)
						.integer("explore_commits", em->total_commits)
						.integer("explore_include_edges", em->total_include_edges)
						.integer("explore_days", static_cast<int64_t>(em->days.size()))
						.integer("explore_hotspots", static_cast<int64_t>(em->hotspots.size()));
				}
				json.end_object();

				const auto summary = std::format(
					"Explore {}: {} files ({}){}", _explore_shown ? "open" : "closed", stats.total_files,
					code::format_bytes(stats.total_bytes),
					em ? std::format(", {} symbols, Health {:.1f}/10 by size, {:.1f} where it changes, NCCD {:.2f}, "
				                     "{} cycles, {} edges",
				                     em->total_symbols, em->line_weighted_health, em->hotspot_health, em->nccd,
				                     em->cycle_count, em->total_include_edges)
					   : std::string{});
				return core::mcp::structured_result(summary, json.str());
			};

			if (_explore_building || _cpp_index_building)
			{
				host.answer_when(call, "explore_info", [this] { return !_explore_building && !_cpp_index_building; },
				                 0.05, 15.0, false, answer);
				return;
			}
			call->finish(answer(true));
		};
		host.add(std::move(t), ui::agent_tier::read, true);
	}
}

void app_state::add_quality_mcp_tools(ui::agent_host& host)
{
	{
		core::mcp::tool t;
		t.name = "change_briefing";
		t.title = "Inspect AI/working-tree change impact, blast radius, complexity, cycles and Code Health";
		t.description =
			"Returns a structured architectural and quality briefing for the changes since the checkpoint, or "
			"the uncommitted changes before one is set: "
			"risk-ordered changed files, 1-hop blast-radius dependents, Cognitive Complexity, max nesting, Code "
			"Health [1..10], Tarjan dependency cycles, Lakos NCCD, duplicate code blocks, git temporal co-change "
			"warnings, missing test counterparts, and workspace lowest-health hotspots. Designed for both human "
			"reviewers and closed-loop coding-agent self-checks.";
		t.input_schema =
			R"json({"type":"object","properties":{"max_files":{"type":"integer","minimum":1,"maximum":200,"description":"Maximum changed files to list (default 40)"},"mark_reviewed":{"type":"string","description":"Optional file path to toggle reviewed state before reporting"}},"additionalProperties":false})json";
		t.annotations.read_only = true;
		t.handler = [this, &host](const core::mcp::call_ptr& call)
		{
			const int max_files = std::clamp(static_cast<int>(call->number("max_files").value_or(40.0)), 1, 200);
			if (call->has("mark_reviewed"))
			{
				const auto p = call->text("mark_reviewed");
				if (!p.empty()) toggle_file_reviewed(core::file_path{p});
			}

			// Ensure Explore model is fresh when answering change_briefing
			if (!_latest_explore_model || call->has("mark_reviewed"))
			{
				make_explore_view();
				rebuild_explore_model();
			}

			auto answer = [this, max_files](const bool /*settled*/ = true)
			{
				return change_briefing_result(max_files);
			};

			if (_explore_building || _cpp_index_building)
			{
				host.answer_when(call, "change_briefing", [this] { return !_explore_building && !_cpp_index_building; },
				                 0.05, 15.0, false, answer);
				return;
			}
			call->finish(answer(true));
		};
		host.add(std::move(t), ui::agent_tier::read, true);
	}

	{
		core::mcp::tool t;
		t.name = "code_quality";
		t.title = "Audit codebase or file quality, coupling, cycles, hotspots and complex functions";
		t.description =
			"Performs a comprehensive architectural and code-quality audit on any clean or dirty workspace (or one "
			"file when `path` is supplied): Code Health [1..10], Lakos NCCD, exact Tarjan SCC dependency cycles "
			"(with member file lists), lowest-health files, Complexity x Churn hotspots, top complex functions "
			"with line spans, coupling (Ca/Ce/Instability), duplicate blocks, and git temporal co-change pairs.";
		t.input_schema =
			R"json({"type":"object","properties":{"path":{"type":"string","description":"Optional relative or absolute file path for a deep single-file audit (coupling, dependents, imports, exact duplicate_locations, complex functions)"},"path_prefix":{"type":"string","description":"Optional workspace-relative folder prefix (e.g. 'src30' or 'src/platform') to scope the audit"},"exclude_tests":{"type":"boolean","description":"Exclude test/spec files from worst_files, hotspots and complex_functions (default true)"},"exclude_generated":{"type":"boolean","description":"Exclude generated/vendored/third-party files (default true)"},"limit":{"type":"integer","minimum":1,"maximum":50,"description":"Maximum rows per list (default 15)"}},"additionalProperties":false})json";
		t.annotations.read_only = true;
		t.handler = [this, &host](const core::mcp::call_ptr& call)
		{
			const auto file_query = call->text("path");
			auto prefix_filter = call->text("path_prefix");
			std::ranges::replace(prefix_filter, '\\', '/');
			while (!prefix_filter.empty() && prefix_filter.front() == '/') prefix_filter.erase(0, 1);
			if (!prefix_filter.empty() && prefix_filter.back() != '/') prefix_filter.push_back('/');
			const bool exclude_tests = call->flag("exclude_tests", true);
			const bool exclude_generated = call->flag("exclude_generated", true);
			const size_t limit = static_cast<size_t>(
				std::clamp(static_cast<int>(call->number("limit").value_or(15.0)), 1, 50));

			if (!_latest_explore_model)
			{
				make_explore_view();
				rebuild_explore_model();
			}

			auto answer = [this, file_query, prefix_filter, exclude_tests, exclude_generated,
			               limit](const bool /*settled*/ = true)
			{
				return code_quality_result(file_query, prefix_filter, exclude_tests, exclude_generated, limit);
			};

			if (_explore_building || _cpp_index_building || (_git_history && _git_history->busy()))
			{
				host.answer_when(call, "code_quality", [this] {
					return !_explore_building && !_cpp_index_building && (!_git_history || !_git_history->busy());
				}, 0.05, 15.0, false, answer);
				return;
			}
			call->finish(answer(true));
		};
		host.add(std::move(t), ui::agent_tier::read, true);
	}
}

core::mcp::tool_result app_state::change_briefing_result(const int max_files)
{
	const auto em = _latest_explore_model ? _latest_explore_model : (_explore_view ? _explore_view->model() : nullptr);
	core::json::writer json;
	json.object().text("baseline", baseline_label());
	if (!em)
	{
		json.integer("total_changed_files", 0).end_object();
		return core::mcp::structured_result("No workspace model available yet.", json.str());
	}

	const auto& cb = em->changes;
	static constexpr const char* role_names[4] = {"core", "logic", "test", "config_docs"};

	json.integer("total_changed_files", static_cast<int64_t>(cb.total_changed_files))
		.integer("reviewed_files", static_cast<int64_t>(cb.reviewed_files))
		.integer("total_added", cb.total_added)
		.integer("total_removed", cb.total_removed)
		.integer("blast_radius_count", static_cast<int64_t>(cb.blast_radius_files.size()))
		.integer("changed_in_cycles", static_cast<int64_t>(cb.changed_in_cycles))
		.integer("total_duplicate_blocks", static_cast<int64_t>(cb.total_duplicate_blocks))
		.integer("missing_test_count", static_cast<int64_t>(cb.missing_test_count))
		.number("workspace_avg_health", em->avg_health)
		.number("workspace_nccd", em->nccd)
		.integer("workspace_cycles", static_cast<int64_t>(em->cycle_count));

	json.key("files").array();
	const size_t limit = std::min<size_t>(cb.items.size(), static_cast<size_t>(max_files));
	for (size_t i = 0; i < limit; ++i)
	{
		const auto& it = cb.items[i];
		const auto& f = em->files[it.file_id];
		json.object()
			.text("path", f.path.str())
			.text("rel_path", f.rel_path)
			.text("role", role_names[std::min<uint8_t>(it.role, 3u)])
			.integer("added", it.added)
			.integer("removed", it.removed)
			.integer("max_complexity", it.max_complexity)
			.integer("max_nesting", it.max_nesting)
			.number("health_score", it.health_score)
			.integer("in_degree", f.in_degree)
			.integer("out_degree", f.out_degree)
			.number("instability", f.instability)
			.boolean("in_cycle", it.in_cycle)
			.integer("duplicate_blocks", it.duplicate_blocks)
			.boolean("has_updated_test", it.has_updated_test)
			.boolean("missing_test", it.missing_test)
			.text("missing_test_name", it.missing_test_name)
			.boolean("reviewed", it.reviewed)
			.integer("complexity_delta", it.complexity_delta)
			.integer("findings", it.findings)
			.number("priority_score", it.priority_score)
			.end_object();
	}
	json.end_array();

	json.key("blast_radius").array();
	std::vector<uint32_t> sorted_blast = cb.blast_radius_files;
	std::ranges::sort(sorted_blast, [&](const uint32_t a, const uint32_t b)
	{ return em->files[a].in_degree > em->files[b].in_degree; });
	const size_t blim = std::min<size_t>(sorted_blast.size(), 30u);
	for (size_t i = 0; i < blim; ++i)
	{
		const auto& bf = em->files[sorted_blast[i]];
		json.object()
			.text("path", bf.path.str())
			.text("rel_path", bf.rel_path)
			.integer("in_degree", bf.in_degree)
			.number("health_score", bf.health_score)
			.end_object();
	}
	json.end_array();

	json.key("temporal_warnings").array();
	for (const auto& w : cb.temporal_warnings) json.text(w);
	json.end_array();

	// Top 10 lowest-health code files in workspace so agents can spot structural debt immediately
	std::vector<uint32_t> code_fids;
	for (uint32_t fid = 0; fid < static_cast<uint32_t>(em->files.size()); ++fid)
		if (code::is_code_category(em->files[fid].cat) && em->files[fid].health_score < 8.5f) code_fids.push_back(fid);
	const size_t wlim = std::min<size_t>(code_fids.size(), 10u);
	if (wlim > 0)
	{
		std::ranges::partial_sort(code_fids, code_fids.begin() + static_cast<ptrdiff_t>(wlim),
		                          [&](const uint32_t a, const uint32_t b)
		{ return em->files[a].health_score < em->files[b].health_score; });
	}
	json.key("worst_health_files").array();
	for (size_t i = 0; i < wlim; ++i)
	{
		const auto& wf = em->files[code_fids[i]];
		json.object()
			.text("rel_path", wf.rel_path)
			.number("health_score", wf.health_score)
			.integer("max_complexity", wf.max_complexity)
			.integer("max_nesting", wf.max_nesting)
			.boolean("in_cycle", wf.in_cycle)
			.end_object();
	}
	json.end_array();
	json.end_object();

	const auto summary = std::format(
		"Change Briefing: {} changed (+{} \xE2\x88\x92{}, {} reviewed), {} blast-radius files, "
		"{} in cycles, {} dup blocks, {} missing tests | Workspace Health {:.1f}/10, NCCD {:.2f}, {} cycles",
		cb.total_changed_files, cb.total_added, cb.total_removed, cb.reviewed_files, cb.blast_radius_files.size(),
		cb.changed_in_cycles, cb.total_duplicate_blocks, cb.missing_test_count, em->avg_health, em->nccd,
		em->cycle_count);
	return core::mcp::structured_result(summary, json.str());
}

core::mcp::tool_result app_state::code_quality_result(const std::string& file_query, const std::string& prefix_filter,
                                                      const bool exclude_tests, const bool exclude_generated,
                                                      const size_t limit)
{
	const auto em = _latest_explore_model ? _latest_explore_model : (_explore_view ? _explore_view->model() : nullptr);
	if (!em)
	{
		core::json::writer json;
		json.object().boolean("ready", false).end_object();
		return core::mcp::structured_result("No workspace model available yet.", json.str());
	}
	if (!file_query.empty()) return file_quality_result(em, file_query, limit);
	return workspace_quality_result(em, prefix_filter, exclude_tests, exclude_generated, limit);
}

// One file's audit: its health, coupling, dependents, imports, duplicates and complex functions
core::mcp::tool_result app_state::file_quality_result(const explore::model_ptr& em, const std::string& file_query,
                                                      const size_t limit)
{
	core::json::writer json;
	std::string qnorm = file_query;
	std::ranges::replace(qnorm, '\\', '/');
	int32_t target_fid = -1;
	if (const auto it = em->path_to_file.find(qnorm); it != em->path_to_file.end())
		target_fid = static_cast<int32_t>(it->second);
	else
	{
		for (uint32_t fid = 0; fid < static_cast<uint32_t>(em->files.size()); ++fid)
		{
			if (core::icmp(em->files[fid].rel_path, qnorm) == 0 || core::icmp(em->files[fid].name, qnorm) == 0)
			{
				target_fid = static_cast<int32_t>(fid);
				break;
			}
		}
	}
	if (target_fid < 0)
		return core::mcp::tool_result::error(std::format("File '{}' not found in workspace.", file_query));

	const auto fid = static_cast<uint32_t>(target_fid);
	const auto& f = em->files[fid];
	const auto dup_locs = explore::find_duplicate_blocks(f.path, limit);
	const uint16_t dups = f.duplicate_blocks > 0 ? f.duplicate_blocks : explore::count_duplicate_blocks(f.path);
	auto f_copy = f;
	f_copy.duplicate_blocks = dups;
	const auto hb = explore::compute_health_breakdown(f_copy);

	auto write_penalties = [](core::json::writer& j, const explore::file_record& rec,
	                          const explore::health_breakdown& b, const uint16_t dup_count)
	{
		j.key("penalties")
			.object()
			.number("complexity", b.complexity)
			.number("nesting", b.nesting)
			.number("size", b.size)
			.number("coupling", b.coupling)
			.number("cycle", b.cycle)
			.number("duplication", b.duplication)
			.end_object();
		j.key("reasons").array();
		if (b.complexity >= 0.25f)
		{
			if (!rec.worst_fn_name.empty())
				j.text(std::format("cx {} ({} @ L{})", rec.max_complexity, rec.worst_fn_name, rec.worst_fn_line));
			else j.text(std::format("cx {}", rec.max_complexity));
		}
		if (b.nesting >= 0.25f) j.text(std::format("nesting {}", rec.max_nesting));
		if (b.size >= 0.25f) j.text(std::format("size {}", code::format_bytes(rec.bytes)));
		if (b.duplication >= 0.25f) j.text(std::format("{} duplicate blocks", dup_count));
		if (b.coupling >= 0.25f) j.text(std::format("Ce {} imports", rec.out_degree));
		if (b.cycle > 0.0f) j.text("dependency cycle");
		j.end_array();
	};

	std::vector<uint32_t> imports;
	std::vector<uint32_t> dependents;
	for (const auto& [u, v] : em->raw_edges)
	{
		if (u == fid) imports.push_back(v);
		else if (v == fid) dependents.push_back(u);
	}

	json.object()
		.text("path", f.path.str())
		.text("rel_path", f.rel_path)
		.text("category", code::category_name(f.cat))
		.boolean("is_test", f.is_test)
		.boolean("is_generated", f.is_generated)
		.integer("bytes", static_cast<int64_t>(f.bytes))
		.integer("symbols", f.symbols)
		.number("health_score", hb.score)
		.integer("max_complexity", f.max_complexity)
		.integer("total_complexity", f.total_complexity)
		.integer("max_nesting", f.max_nesting)
		.text("worst_fn", f.worst_fn_name)
		.integer("worst_fn_line", f.worst_fn_line)
		.integer("in_degree", f.in_degree)
		.integer("out_degree", f.out_degree)
		.number("instability", f.instability)
		.boolean("in_cycle", f.in_cycle)
		.integer("duplicate_blocks", dups)
		.integer("commits", f.commits)
		.integer("churn_lines", f.churn_lines)
		.integer("sum_of_coupling", f.sum_of_coupling);
	write_penalties(json, f, hb, dups);

	json.key("duplicate_locations").array();
	for (const auto& dl : dup_locs)
	{
		json.object()
			.integer("line_a", dl.line_a)
			.integer("line_b", dl.line_b)
			.text("snippet", dl.snippet)
			.end_object();
	}
	json.end_array();

	json.key("imports").array();
	for (size_t i = 0; i < std::min<size_t>(imports.size(), 40u); ++i) json.text(em->files[imports[i]].rel_path);
	json.end_array();

	json.key("dependents").array();
	for (size_t i = 0; i < std::min<size_t>(dependents.size(), 40u); ++i) json.text(em->files[dependents[i]].rel_path);
	json.end_array();

	json.key("temporal_partners").array();
	for (const auto& tp : em->temporal_couples)
	{
		if (tp.file_a != fid && tp.file_b != fid) continue;
		const uint32_t other = tp.file_a == fid ? tp.file_b : tp.file_a;
		json.object()
			.text("rel_path", em->files[other].rel_path)
			.integer("shared_commits", tp.shared_commits)
			.number("strength", tp.strength)
			.boolean("cross_folder", tp.cross_folder)
			.end_object();
	}
	json.end_array();

	json.key("complex_functions").array();
	if (_cpp_index)
	{
		if (const auto idx_fid = _cpp_index->find_file(f.path.str()); idx_fid != 0)
		{
			const auto syms = _cpp_index->in_file(idx_fid);
			std::vector<cpp::symbol> fns;
			for (const auto& s : syms)
				if (s.complexity > 0 || s.end_line > s.line + 30) fns.push_back(s);
			std::ranges::sort(fns, [](const cpp::symbol& a, const cpp::symbol& b)
			{
				if (a.complexity != b.complexity) return a.complexity > b.complexity;
				return (a.end_line - a.line) > (b.end_line - b.line);
			});
			for (size_t i = 0; i < std::min(fns.size(), limit); ++i)
			{
				const auto& s = fns[i];
				const uint32_t end_ln = std::max(s.line, s.end_line);
				json.object()
					.text("name", _cpp_index->name_of(s))
					.text("scope", _cpp_index->scope_of(s))
					.integer("line", static_cast<int64_t>(s.line) + 1)
					.integer("end_line", static_cast<int64_t>(end_ln) + 1)
					.integer("lines", static_cast<int64_t>(end_ln - s.line + 1))
					.integer("complexity", s.complexity)
					.integer("max_nesting", s.max_nesting)
					.end_object();
			}
		}
	}
	json.end_array().end_object();

	const auto summary = std::format(
		"{}: Health {:.1f}/10, max cx {} (nest {}), Ca {} / Ce {} (I={:.2f}), {} dup blocks, {} commits", f.rel_path,
		f.health_score, f.max_complexity, f.max_nesting, f.in_degree, f.out_degree, f.instability, dups, f.commits);
	return core::mcp::structured_result(summary, json.str());
}

// The workspace's audit, or a folder's: cycles, the least healthy files, hotspots, complex functions, files that
// change together, each subfolder side by side, and copy-paste debt
core::mcp::tool_result app_state::workspace_quality_result(const explore::model_ptr& em,
                                                           const std::string& prefix_filter, const bool exclude_tests,
                                                           const bool exclude_generated, const size_t limit)
{
	core::json::writer json;
	auto in_scope = [&](const explore::file_record& f) -> bool
	{
		if (!prefix_filter.empty())
		{
			if (f.rel_path.size() < prefix_filter.size() ||
			    core::icmp(std::string_view(f.rel_path).substr(0, prefix_filter.size()), prefix_filter) != 0)
				return false;
		}
		if (exclude_tests && f.is_test) return false;
		if (exclude_generated && f.is_generated) return false;
		return true;
	};

	// Workspace-wide (or path_prefix-scoped) quality audit
	uint32_t code_files = 0;
	double scoped_health_sum = 0.0;
	uint32_t scoped_cycles = 0;
	std::vector<uint32_t> code_fids;
	for (uint32_t fid = 0; fid < static_cast<uint32_t>(em->files.size()); ++fid)
	{
		const auto& f = em->files[fid];
		if (!code::is_code_category(f.cat) || !in_scope(f)) continue;
		++code_files;
		scoped_health_sum += f.health_score;
		if (f.in_cycle) ++scoped_cycles;
		code_fids.push_back(fid);
	}
	const double shown_health = code_files > 0 ? (scoped_health_sum / static_cast<double>(code_files)) : em->avg_health;

	json.object()
		.text("path_prefix", prefix_filter)
		.number("avg_health", shown_health)
		.number("nccd", em->nccd)
		.integer("cycle_count", static_cast<int64_t>(em->cycle_count))
		.integer("cyclic_files", static_cast<int64_t>(prefix_filter.empty() ? em->cyclic_files : scoped_cycles))
		.integer("dsm_cycle_cells", static_cast<int64_t>(em->dsm.cycle_cells))
		.integer("total_files", static_cast<int64_t>(em->files.size()))
		.integer("code_files", static_cast<int64_t>(code_files))
		.integer("total_symbols", em->total_symbols)
		.integer("total_edges", em->total_include_edges)
		.integer("total_commits", em->total_commits);

	// 1. Exact Tarjan SCC dependency cycles
	json.key("cycles").array();
	size_t cyc_shown = 0;
	for (const auto& cg : em->cycles)
	{
		if (!prefix_filter.empty())
		{
			bool any_in = false;
			for (const uint32_t fid : cg.file_ids)
				if (in_scope(em->files[fid]))
				{
					any_in = true;
					break;
				}
			if (!any_in) continue;
		}
		json.object().integer("size", static_cast<int64_t>(cg.file_ids.size())).key("files").array();
		for (size_t fi = 0; fi < std::min<size_t>(cg.file_ids.size(), 20u); ++fi)
			json.text(em->files[cg.file_ids[fi]].rel_path);
		json.end_array().end_object();
		if (++cyc_shown >= limit) break;
	}
	json.end_array();

	// 2. Lowest-health files
	const size_t wlim = std::min(code_fids.size(), limit);
	if (wlim > 0)
	{
		std::ranges::partial_sort(code_fids, code_fids.begin() + static_cast<ptrdiff_t>(wlim),
		                          [&](const uint32_t a, const uint32_t b)
		{
			if (std::abs(em->files[a].health_score - em->files[b].health_score) > 0.05f)
				return em->files[a].health_score < em->files[b].health_score;
			return em->files[a].max_complexity > em->files[b].max_complexity;
		});
	}
	json.key("worst_files").array();
	for (size_t i = 0; i < wlim; ++i)
	{
		const auto& f = em->files[code_fids[i]];
		const auto hb = explore::compute_health_breakdown(f);
		json.object()
			.text("rel_path", f.rel_path)
			.number("health_score", f.health_score)
			.integer("max_complexity", f.max_complexity)
			.integer("total_complexity", f.total_complexity)
			.integer("max_nesting", f.max_nesting)
			.integer("duplicate_blocks", f.duplicate_blocks)
			.text("worst_fn", f.worst_fn_name)
			.integer("worst_fn_line", f.worst_fn_line)
			.integer("bytes", static_cast<int64_t>(f.bytes))
			.integer("in_degree", f.in_degree)
			.integer("out_degree", f.out_degree)
			.number("instability", f.instability)
			.boolean("in_cycle", f.in_cycle)
			.integer("commits", f.commits)
			.integer("churn_lines", f.churn_lines)
			.boolean("is_test", f.is_test);
		json.key("penalties")
			.object()
			.number("complexity", hb.complexity)
			.number("nesting", hb.nesting)
			.number("size", hb.size)
			.number("coupling", hb.coupling)
			.number("cycle", hb.cycle)
			.number("duplication", hb.duplication)
			.end_object();
		json.key("reasons").array();
		if (hb.complexity >= 0.25f)
		{
			if (!f.worst_fn_name.empty())
				json.text(std::format("cx {} ({} @ L{})", f.max_complexity, f.worst_fn_name, f.worst_fn_line));
			else json.text(std::format("cx {}", f.max_complexity));
		}
		if (hb.nesting >= 0.25f) json.text(std::format("nesting {}", f.max_nesting));
		if (hb.size >= 0.25f) json.text(std::format("size {}", code::format_bytes(f.bytes)));
		if (hb.duplication >= 0.25f) json.text(std::format("{} duplicate blocks", f.duplicate_blocks));
		if (hb.coupling >= 0.25f) json.text(std::format("Ce {} imports", f.out_degree));
		if (hb.cycle > 0.0f) json.text("dependency cycle");
		json.end_array().end_object();
	}
	json.end_array();

	// 3. Top Complexity x Churn hotspots
	json.key("hotspots").array();
	size_t hshown = 0;
	for (const auto& hp : em->hotspots)
	{
		const auto& f = em->files[hp.file_id];
		if (!in_scope(f)) continue;
		json.object()
			.text("rel_path", f.rel_path)
			.number("score", hp.score)
			.number("health_score", f.health_score)
			.integer("max_complexity", f.max_complexity)
			.integer("commits", f.commits)
			.integer("churn_lines", f.churn_lines)
			.integer("in_degree", f.in_degree)
			.end_object();
		if (++hshown >= limit) break;
	}
	json.end_array();

	// 4. Workspace-wide top complex functions
	struct top_fn
	{
		uint32_t file_id = 0;
		cpp::symbol sym;
	};
	std::vector<top_fn> all_fns;
	if (_cpp_index)
	{
		_cpp_index->for_each_file([&](const uint32_t idx_fid, const std::span<const cpp::symbol> syms)
		{
			std::string key(_cpp_index->file_path(idx_fid));
			std::ranges::replace(key, '\\', '/');
			const auto fit = em->path_to_file.find(key);
			if (fit == em->path_to_file.end() || !in_scope(em->files[fit->second])) return;
			for (const auto& s : syms)
				if (s.complexity >= 10) all_fns.push_back({fit->second, s});
		});
	}
	const size_t flim = std::min(all_fns.size(), limit);
	if (flim > 0)
	{
		std::ranges::partial_sort(all_fns, all_fns.begin() + static_cast<ptrdiff_t>(flim),
		                          [](const top_fn& a, const top_fn& b)
		{
			if (a.sym.complexity != b.sym.complexity) return a.sym.complexity > b.sym.complexity;
			return a.sym.max_nesting > b.sym.max_nesting;
		});
	}
	json.key("complex_functions").array();
	for (size_t i = 0; i < flim; ++i)
	{
		const auto& tf = all_fns[i];
		const uint32_t end_ln = std::max(tf.sym.line, tf.sym.end_line);
		json.object()
			.text("name", _cpp_index->name_of(tf.sym))
			.text("scope", _cpp_index->scope_of(tf.sym))
			.text("rel_path", em->files[tf.file_id].rel_path)
			.integer("line", static_cast<int64_t>(tf.sym.line) + 1)
			.integer("end_line", static_cast<int64_t>(end_ln) + 1)
			.integer("lines", static_cast<int64_t>(end_ln - tf.sym.line + 1))
			.integer("complexity", tf.sym.complexity)
			.integer("max_nesting", tf.sym.max_nesting)
			.end_object();
	}
	json.end_array();

	// 5. Top git temporal co-change pairs
	json.key("temporal_couples").array();
	size_t tshown = 0;
	for (const auto& tp : em->temporal_couples)
	{
		if (!prefix_filter.empty() && !in_scope(em->files[tp.file_a]) && !in_scope(em->files[tp.file_b])) continue;
		json.object()
			.text("file_a", em->files[tp.file_a].rel_path)
			.text("file_b", em->files[tp.file_b].rel_path)
			.integer("shared_commits", tp.shared_commits)
			.number("strength", tp.strength)
			.boolean("cross_folder", tp.cross_folder)
			.end_object();
		if (++tshown >= limit) break;
	}
	json.end_array();

	// 6. Immediate subfolder / repo rollup (relative to path_prefix) for side-by-side comparison
	struct folder_agg
	{
		std::string name;
		uint32_t files = 0;
		double health_sum = 0.0;
		uint16_t max_cx = 0;
		uint32_t dups = 0;
		uint32_t cyclic = 0;
		float worst_health = 11.0f;
		uint32_t worst_fid = 0;
	};
	std::unordered_map<std::string, folder_agg, core::ihash, core::ieq> folder_map;
	for (const uint32_t fid : code_fids)
	{
		const auto& f = em->files[fid];
		const std::string_view rem = std::string_view(f.rel_path)
		                                 .substr(std::min(prefix_filter.size(), f.rel_path.size()));
		const auto sl = rem.find('/');
		const std::string key = sl == std::string_view::npos ? std::string("(root)") : std::string(rem.substr(0, sl));
		auto& agg = folder_map[key];
		if (agg.name.empty()) agg.name = key;
		++agg.files;
		agg.health_sum += f.health_score;
		agg.max_cx = std::max(agg.max_cx, f.max_complexity);
		agg.dups += f.duplicate_blocks;
		if (f.in_cycle) ++agg.cyclic;
		if (f.health_score < agg.worst_health)
		{
			agg.worst_health = f.health_score;
			agg.worst_fid = fid;
		}
	}
	std::vector<folder_agg> folders;
	folders.reserve(folder_map.size());
	for (auto& [_, agg] : folder_map) folders.push_back(std::move(agg));
	std::ranges::sort(folders, [](const folder_agg& a, const folder_agg& b)
	{
		const double ha = a.files ? a.health_sum / a.files : 10.0;
		const double hb = b.files ? b.health_sum / b.files : 10.0;
		if (std::abs(ha - hb) > 0.01) return ha < hb;
		return a.files > b.files;
	});
	json.key("folders").array();
	for (size_t i = 0; i < std::min<size_t>(folders.size(), std::max<size_t>(limit, 25u)); ++i)
	{
		const auto& ag = folders[i];
		const auto& wf = em->files[ag.worst_fid];
		json.object()
			.text("folder", ag.name)
			.integer("files", ag.files)
			.number("avg_health", ag.files ? ag.health_sum / ag.files : 10.0)
			.integer("max_complexity", ag.max_cx)
			.integer("duplicate_blocks", ag.dups)
			.integer("cyclic_files", ag.cyclic)
			.text("worst_file", wf.rel_path)
			.number("worst_health", wf.health_score)
			.text("worst_fn", wf.worst_fn_name)
			.end_object();
	}
	json.end_array();

	// 7. Most duplicated files (copy-paste debt ranked independently of complexity)
	std::vector<uint32_t> dup_fids;
	for (const uint32_t fid : code_fids)
		if (em->files[fid].duplicate_blocks >= 2) dup_fids.push_back(fid);
	const size_t dlim = std::min(dup_fids.size(), limit);
	if (dlim > 0)
	{
		std::ranges::partial_sort(dup_fids, dup_fids.begin() + static_cast<ptrdiff_t>(dlim),
		                          [&](const uint32_t a, const uint32_t b)
		{
			if (em->files[a].duplicate_blocks != em->files[b].duplicate_blocks)
				return em->files[a].duplicate_blocks > em->files[b].duplicate_blocks;
			return em->files[a].health_score < em->files[b].health_score;
		});
	}
	json.key("duplicated_files").array();
	for (size_t i = 0; i < dlim; ++i)
	{
		const auto& df = em->files[dup_fids[i]];
		json.object()
			.text("rel_path", df.rel_path)
			.integer("duplicate_blocks", df.duplicate_blocks)
			.number("health_score", df.health_score)
			.integer("max_complexity", df.max_complexity)
			.end_object();
	}
	json.end_array().end_object();

	const auto summary =
		std::format("Code Quality{}: Health {:.1f}/10, NCCD {:.2f}, {} cycles ({} cyclic files), {} code files, "
	                "{} edges, {} commits, {} temporal couples",
	                prefix_filter.empty() ? std::string{} : std::format(" ({})", prefix_filter), shown_health, em->nccd,
	                em->cycle_count, prefix_filter.empty() ? em->cyclic_files : scoped_cycles, code_files,
	                em->total_include_edges, em->total_commits, tshown);
	return core::mcp::structured_result(summary, json.str());
}
