// quick_open.cpp — The address box's providers, and the catalogs they match against off the UI thread.

#include "pch.h"

#include "quick_open.h"

#include "app_state.h"
#include "document.h"

namespace quick_open
{
	using ui::completion_item;
	using ui::completion_items;
	using ui::completion_job;
	using ui::completion_query;
	using ui::completion_results;

	namespace
	{
		constexpr size_t max_file_results = 60;
		constexpr size_t max_recent_shown = 20;
		constexpr size_t max_symbol_results = 100;
		constexpr std::string_view em_dash = "\xE2\x80\x94";

		// One per worker, so ranking allocates its matrices once rather than per keystroke
		core::fuzzy::scratch& scratch()
		{
			thread_local core::fuzzy::scratch s;
			return s;
		}

		bool same_text(const std::string_view a, const std::string_view b)
		{
			return core::case_insensitive_path_identity ? core::icmp(a, b) == 0 : a == b;
		}

		// A path as the box shows it: from the root where it is inside it
		std::string relative_text(const core::file_path& root, const core::file_path& path)
		{
			auto text = path.str();
			if (root.is_empty() || !workspace::contains(root, path)) return text;
			auto start = root.str().size();
			while (start < text.size() && core::is_path_sep(text[start])) ++start;
			return text.substr(start);
		}

		// What a menu's text reads as in the palette: its marked letter unmarked and && a single &
		std::string plain_menu_text(const std::string_view text)
		{
			std::string result;
			for (size_t i = 0; i < text.size(); ++i)
			{
				if (text[i] == '&' && i + 1 < text.size() && text[i + 1] == '&') ++i;
				else if (text[i] == '&') continue;
				result += text[i];
			}
			return result;
		}

		// The name and folder an item shows for a file, matched and highlighted against the query
		completion_item file_item(const core::fuzzy::query& q, const std::string_view relative, const size_t name_at,
		                          const int score)
		{
			completion_item item;
			item.icon = icon_index::document;
			item.text = relative.substr(name_at);
			item.description = name_at > 0 ? relative.substr(0, name_at - 1) : std::string_view{};
			item.edit_text = relative;
			item.score = score;

			if (!q.empty())
			{
				core::fuzzy::item_spans spans;
				(void)core::fuzzy::score_item(q, item.text, item.description, scratch(), &spans,
				                              core::preferred_path_sep);
				item.text_spans = std::move(spans.label);
				item.description_spans = std::move(spans.description);
			}

			return item;
		}

		// Runs use with Rethinkify, where the results have one to reach: a measurement's have none
		void reach(const app_link& app, const std::function<void(app_state&)>& use)
		{
			if (app) app(use);
		}

		std::function<void()> open_action(const app_link& app, core::file_path path, const int line, const int column)
		{
			return [app, path, line, column]
			{
				reach(app, [&](app_state& a) { a.open_location(path, line, column); });
			};
		}

		size_t name_offset(const std::string_view relative)
		{
			const auto slash = relative.find_last_of("\\/");
			return slash == std::string_view::npos ? 0 : slash + 1;
		}

		std::optional<completion_item> whole_path_item(const std::string_view text, const app_link& app,
		                                               const int line, const int column)
		{
			if (!core::is_path(text)) return std::nullopt;
			const core::file_path path{text};
			completion_item item;
			item.text = std::string(path.name().sv().empty() ? text : path.name().sv());
			item.description = std::string(text);
			if (platform::is_directory(path))
			{
				item.icon = icon_index::open_folder;
				item.detail = "open folder";
				item.action = [app, path] { reach(app, [&](app_state& a) { (void)a.open_folder(path); }); };
			}
			else if (platform::exists(path))
			{
				item.icon = icon_index::document;
				item.action = open_action(app, path, line, column);
			}
			else return std::nullopt;
			return item;
		}

		// Files by name, the default
		class files_provider final : public ui::completion_provider
		{
			app_state& _app;

		public:
			explicit files_provider(app_state& app) : _app(app) {}

			[[nodiscard]] std::string placeholder() const override { return "Search files by name"; }

			completion_job prepare(const completion_query& q) override
			{
				file_snapshot s;
				s.catalog = _app.file_catalog();
				s.app = _app.link();

				const auto active = _app.active_item() ? _app.active_item()->path : core::file_path{};
				const auto root = _app.root_item() ? _app.root_item()->path : core::file_path{};

				for (const auto& path : _app._recent_files)
				{
					if (s.recent.size() >= max_recent_shown) break;
					if (path != active && workspace::contains(root, path)) s.recent.push_back(path);
				}

				for (const auto& folder : _app.recent_root_folders())
					if (!folder.is_empty() && folder != root) s.folders.push_back(folder);

				if (_app._repos.size() > 1)
					for (const auto& r : _app._repos)
						s.repositories.push_back({r.name, r.path, workspace::describe_status(r)});

				if (const auto* def = _app.get_commands().find(command_id::file_open_folder))
					s.open_folder_keys = ui::accelerator_text(*def->command);

				return [q, s = std::move(s)]
				{
					return find_files(q, s);
				};
			}

			// Enter where nothing matched: a path, from the root or whole, opens as it is - a folder as the workspace
			void commit(const completion_query& q, const completion_item* item) override
			{
				if (item) return;

				const auto at = parse_position(q.text);
				if (at.pattern.empty()) return;

				const auto root = _app.root_item() ? _app.root_item()->path : core::file_path{};
				const auto path = core::is_path(at.pattern) || root.is_empty()
				                      ? core::file_path{at.pattern}
				                      : core::folder_path{root.str()}.combine_file(at.pattern);

				if (core::is_path(at.pattern) && platform::is_directory(path)) (void)_app.open_folder(path);
				else if (platform::exists(path)) _app.open_location(path, at.line - 1, at.column - 1);
				else _app.set_message(std::format("No file matches '{}'.", q.text));
			}
		};

		// Commands, '>': everything the menus offer now, titled by the menus they are in
		class commands_provider final : public ui::completion_provider
		{
			app_state& _app;

			// listed holds the ids of the commands added to out, which keeps them alive
			void collect(completion_items& out, const std::vector<ui::command_ptr>& commands,
			             std::vector<std::string>& path, std::unordered_set<std::string_view>& listed,
			             const app_link& app, const bool row = false) const
			{
				for (const auto& c : commands)
				{
					if (!c || !c->visible) continue;

					if (c->menu)
					{
						path.push_back(plain_menu_text(c->text));
						collect(out, c->menu(), path, listed, app);
						path.pop_back();
						continue;
					}

					// A row's buttons are commands each
					if (!c->buttons.empty())
					{
						collect(out, c->buttons, path, listed, app, true);
						continue;
					}

					if (!c->enable || !c->invoke) continue;
					if (c->id == command_name(command_id::nav_command_palette)) continue;
					// One the menus offer twice is listed once, where it is first
					if (!c->id.empty() && !listed.insert(c->id).second) continue;

					// A button is named by the table, rather than by what it shows: Reset Zoom, not 100%
					const auto* def = row ? _app.get_commands().find(c->id) : nullptr;

					completion_item item;
					item.icon = icon_index::command;
					const auto title = plain_menu_text(def ? def->command->text : c->text);
					// A submenu's name, as VS Code's categories are, where the title does not start with it already
					for (const auto& part : path)
						if (!title.starts_with(part)) item.text += part + ": ";
					item.text += title;
					item.detail = ui::accelerator_text(*c);
					item.edit_text = ">" + item.text;
					item.action = [app, c, title = item.text]
					{
						reach(app, [&](app_state& a)
						{
							a.remember_command(title);
							ui::run_command(c);
						});
					};
					out.push_back(std::move(item));
				}
			}

		public:
			explicit commands_provider(app_state& app) : _app(app) {}

			[[nodiscard]] std::string placeholder() const override { return "Type the name of a command"; }

			completion_job prepare(const completion_query& q) override
			{
				completion_items all;
				std::vector<std::string> path;
				std::unordered_set<std::string_view> listed;
				collect(all, _app.build_menu(), path, listed, _app.link());

				return [q, all = std::move(all), recent = _app._recent_commands]() mutable
				{
					completion_results r;
					const auto query = core::fuzzy::prepare(q.text);
					completion_items used;
					completion_items others;

					for (auto& item : all)
					{
						if (!query.empty())
						{
							core::fuzzy::item_spans spans;
							item.score = core::fuzzy::score_item(query, item.text, {}, scratch(), &spans);
							if (item.score <= 0) continue;
							item.text_spans = std::move(spans.label);
						}

						const auto when = std::ranges::find(recent, item.text);
						if (when != recent.end())
						{
							item.section = "recently used";
							// Kept in the order they were used
							item.score = static_cast<int>(recent.end() - when);
							used.push_back(std::move(item));
						}
						else
						{
							item.section = "other commands";
							others.push_back(std::move(item));
						}
					}

					ui::sort_completions(used);
					if (query.empty())
						std::ranges::stable_sort(others, [](const completion_item& l, const completion_item& r)
						{ return core::icmp(l.text, r.text) < 0; });
					else ui::sort_completions(others);

					// The rest are "other" only beside some recently used
					if (used.empty())
						for (auto& item : others) item.section.clear();

					r.items = std::move(used);
					r.items.insert(r.items.end(), std::make_move_iterator(others.begin()),
					               std::make_move_iterator(others.end()));
					if (r.items.empty()) r.message = "No command matches";
					return r;
				};
			}
		};

		// A line, ':' - "42", or "42:7" for a column too
		class line_provider final : public ui::completion_provider
		{
			app_state& _app;

			static bool parse(const std::string_view text, int& line, int& column)
			{
				const auto split = text.find_first_of(":,");
				const auto line_text = text.substr(0, split);
				const auto column_text = split == std::string_view::npos ? std::string_view{} : text.substr(split + 1);
				line = 0;
				column = 0;
				const auto read = [](const std::string_view t, int& out)
				{
					const auto r = std::from_chars(t.data(), t.data() + t.size(), out);
					return r.ec == std::errc{} && r.ptr == t.data() + t.size();
				};
				return read(line_text, line) && (column_text.empty() || read(column_text, column));
			}

		public:
			explicit line_provider(app_state& app) : _app(app) {}

			[[nodiscard]] std::string placeholder() const override { return "Type a line number"; }

			completion_job prepare(const completion_query& q) override
			{
				const auto item = _app.active_item();
				const auto& d = _app.doc();
				const auto open = item && !item->is_folder && d && !d->empty();
				const auto lines = open ? static_cast<int>(d->size()) : 0;
				const auto caret = open ? d->cursor_pos() : text_location{};

				return [q, open, lines, caret, app = _app.link()]
				{
					completion_results r;
					if (!open)
					{
						r.message = "Open a document to go to a line in it";
						return r;
					}

					auto line = 0;
					auto column = 0;
					if (q.text.empty())
					{
						r.message = std::format("Line {}, column {}. Type a line number from 1 to {}.", caret.y + 1,
						                        caret.x + 1, lines);
						return r;
					}

					if (!parse(q.text, line, column) || line < 1 || line > lines)
					{
						r.message = std::format("Type a line number from 1 to {}.", lines);
						return r;
					}

					completion_item go;
					go.icon = icon_index::go_to_line;
					go.text = column > 0 ? std::format("Go to line {}, column {}", line, column)
					                     : std::format("Go to line {}", line);
					go.action = [app, line, column]
					{
						reach(app, [&](app_state& a) { a.go_to_line(line - 1, std::max(column - 1, 0)); });
					};
					r.items.push_back(std::move(go));
					return r;
				};
			}
		};

		// A symbol in the document, '@': its C/C++ declarations, or a Markdown document's headings
		class symbol_provider final : public ui::completion_provider
		{
			app_state& _app;

		public:
			explicit symbol_provider(app_state& app) : _app(app) {}

			[[nodiscard]] std::string placeholder() const override
			{
				return "Type the name of a symbol in the document";
			}

			completion_job prepare(const completion_query& q) override
			{
				const auto item = _app.active_item();
				const auto path = item ? item->path : core::file_path{};
				const auto markdown = is_markdown_path(path);

				return [q, path, markdown, symbols = _app.document_symbols(), app = _app.link()]
				{
					completion_results r;
					const auto query = core::fuzzy::prepare(q.text);

					for (const auto& s : symbols)
					{
						completion_item i;
						i.icon = markdown ? icon_index::heading : icon_index::symbol;
						i.text = s.name;
						i.description = s.scope.empty() ? std::string(s.kind)
						                                : std::format("{} in {}", s.kind, s.scope);
						i.detail = std::format(":{}", s.line + 1);
						i.edit_text = "@" + s.name;

						if (!query.empty())
						{
							core::fuzzy::item_spans spans;
							i.score = core::fuzzy::score_item(query, i.text, {}, scratch(), &spans);
							if (i.score <= 0) continue;
							i.text_spans = std::move(spans.label);
						}

						i.action = [app, path, line = s.line, column = s.column, length = s.length]
						{
							reach(app, [&](app_state& a) { a.open_location(path, line, column, length); });
						};
						r.items.push_back(std::move(i));
					}

					// In the order of the document until something is typed
					if (!query.empty()) ui::sort_completions(r.items);
					if (r.items.empty())
						r.message = symbols.empty() ? std::string("No symbols in this document")
						                            : std::format("No symbol matches '{}'", q.text);
					return r;
				};
			}
		};

		// A C/C++ symbol anywhere in the workspace, '#'
		class workspace_symbol_provider final : public ui::completion_provider
		{
			app_state& _app;

		public:
			explicit workspace_symbol_provider(app_state& app) : _app(app) {}

			[[nodiscard]] std::string placeholder() const override { return "Type the name of a C or C++ declaration"; }

			completion_job prepare(const completion_query& q) override
			{
				const auto root = _app.root_item() ? _app.root_item()->path : core::file_path{};

				return [q, root, catalog = _app._symbols, app = _app.link()]
				{
					if (!catalog)
					{
						completion_results r;
						r.message = "No C or C++ declarations have been indexed in this folder";
						return r;
					}

					return find_workspace_symbols(q, *catalog, root, app);
				};
			}
		};

		// Text in the document, '/': a row for each match, in the order of the document, the first after the caret
		// chosen first; F3 and Shift+F3 then step through them in the editor
		class find_provider final : public ui::completion_provider
		{
			static constexpr size_t max_matches = 1000;
			app_state& _app;

		public:
			explicit find_provider(app_state& app) : _app(app) {}

			[[nodiscard]] std::string placeholder() const override { return "Type text to find in the document"; }

			completion_job prepare(const completion_query& q) override
			{
				const auto open = _app.can_find_in_document();
				const auto& d = _app.doc();
				auto lines = open && !q.text.empty() ? app_state::snapshot_document_lines(*d)
				                                     : std::vector<std::string>{};
				const auto selection = open ? d->selection() : text_selection{};

				return [q, open, lines = std::move(lines), selection, app = _app.link()]
				{
					completion_results r;
					if constexpr (!core::windows_path_semantics)
					{
						// An existing POSIX path takes precedence over the '/' find prefix.
						if (q.prefix == "/" && !q.text.empty())
						{
							const auto text = q.full_text();
							const auto at = parse_position(text);
							if (auto item = whole_path_item(at.pattern, app, at.line, at.column))
							{
								r.items.push_back(std::move(*item));
								return r;
							}
						}
					}
					if (!open)
					{
						r.message = "Open a document in the editor to find text in it";
						return r;
					}
					if (q.text.empty())
					{
						r.message = "Type text to find in the document; F3 finds it again";
						return r;
					}

					const auto matches = find_text(lines, q.text, max_matches);
					if (q.overtaken()) return r;
					if (matches.empty())
					{
						r.message = std::format("No match for '{}'{}", q.text,
						                        matches_case(q.text) ? " (case counts: the text has a capital)" : "");
						return r;
					}

					const auto count = static_cast<int>(matches.size());
					const auto more = matches.size() >= max_matches ? "+" : "";
					for (auto i = 0; i < count; ++i)
					{
						const auto& m = matches[static_cast<size_t>(i)];
						const std::string_view line = lines[static_cast<size_t>(m.line)];

						// The line from its first word, with as much before the match as reads well
						auto start = line.find_first_not_of(" \t");
						if (start == std::string_view::npos || start > static_cast<size_t>(m.column)) start = 0;
						if (static_cast<size_t>(m.column) > start + 60)
						{
							start = static_cast<size_t>(m.column) - 40;
							while (start > 0 && core::is_utf8_continuation(line[start])) --start;
						}
						auto end = std::min(line.size(), start + 200);
						while (end < line.size() && core::is_utf8_continuation(line[end])) ++end;

						completion_item item;
						item.icon = icon_index::find;
						item.text = std::string(line.substr(start, end - start));
						item.text_spans.push_back({static_cast<uint32_t>(static_cast<size_t>(m.column) - start),
						                           static_cast<uint32_t>(m.length)});
						item.detail = std::format(":{}", m.line + 1);
						item.action = [app, text = q.text, m, i, count, more]
						{
							reach(app, [&](app_state& a) { a.select_match(text, m, i, count, more); });
						};
						r.items.push_back(std::move(item));
					}
					r.selected = std::max(0, next_match(matches, selection, true));
					return r;
				};
			}
		};

		// Text in files, '%': Rethinkify's own search, in its panel
		class text_search_provider final : public ui::completion_provider
		{
			app_state& _app;

		public:
			explicit text_search_provider(app_state& app) : _app(app) {}

			[[nodiscard]] std::string placeholder() const override { return "Type text to search for in files"; }

			completion_job prepare(const completion_query& q) override
			{
				return [q, app = _app.link()]
				{
					completion_results r;
					if (q.text.empty())
					{
						r.message = "Type text to search for in the folder's files";
						return r;
					}

					completion_item item;
					item.icon = icon_index::text_search;
					item.text = std::format("Search files for '{}'", q.text);
					item.description = "in the search panel";
					item.action = [app, text = q.text]
					{
						reach(app, [&](app_state& a) { a.search_in_files(text); });
					};
					r.items.push_back(std::move(item));
					return r;
				};
			}
		};

		// A folder's entries, for a breadcrumb: typing filters them, and a folder chosen is gone into
		class folder_provider final : public ui::completion_provider
		{
			app_state& _app;
			core::file_path _folder;

			struct entry
			{
				std::string name;
				core::file_path path;
				bool folder = false;
			};

		public:
			folder_provider(app_state& app, const core::file_path folder) : _app(app), _folder(folder) {}

			[[nodiscard]] std::string placeholder() const override
			{
				return std::format("Go to a file in {}", std::string(_folder.name().sv()));
			}

			completion_job prepare(const completion_query& q) override
			{
				// "src\ap": the entries of src that match "ap"
				const auto split = q.text.find_last_of("\\/");
				const auto within = split == std::string::npos ? std::string{} : q.text.substr(0, split + 1);
				const auto filter = split == std::string::npos ? q.text : q.text.substr(split + 1);

				auto folder = _folder;
				size_t start = 0;
				while (start < within.size())
				{
					auto end = within.find_first_of("\\/", start);
					if (end == std::string::npos) end = within.size();
					if (end > start)
						folder = core::folder_path{folder.str()}.combine_file(within.substr(start, end - start));
					start = end + 1;
				}

				// What the index holds is listed from it; a folder it has not listed is read on the worker
				std::vector<entry> entries;
				auto listed = false;
				if (const auto item = find_item_recursively(_app.root_item(), folder);
				    item && item->is_folder && !item->lazy)
				{
					for (const auto& child : item->children)
						if (!child->is_deleted) entries.push_back({child->name, child->path, child->is_folder});
					listed = true;
				}

				return [q, folder, within, filter, entries = std::move(entries), listed, app = _app.link()]() mutable
				{
					if (!listed)
					{
						const auto contents = platform::iterate_file_items(core::folder_path{folder.str()}, false);
						for (const auto& f : contents.folders)
							if (core::icmp(f.name.sv(), ".git") != 0)
								entries.push_back({std::string(f.name.sv()),
								                   core::folder_path{folder.str()}.combine_file(f.name.sv()), true});
						for (const auto& f : contents.files)
							entries.push_back({std::string(f.name.sv()), core::file_path{f.folder, f.name}, false});
					}

					completion_results r;
					const auto query = core::fuzzy::prepare(filter);

					if (!within.empty())
					{
						const auto up = within.substr(0, within.size() - 1);
						const auto parent = up.find_last_of("\\/");
						completion_item item;
						item.icon = icon_index::folder;
						item.text = "..";
						item.edit_text = parent == std::string::npos ? std::string{} : up.substr(0, parent + 1);
						item.accept_on_enter = true;
						r.items.push_back(std::move(item));
					}

					completion_items found;
					for (const auto& e : entries)
					{
						completion_item item;
						item.icon = e.folder ? icon_index::folder : icon_index::document;
						item.text = e.name;
						if (!query.empty())
						{
							core::fuzzy::item_spans spans;
							item.score = core::fuzzy::score_item(query, item.text, {}, scratch(), &spans);
							if (item.score <= 0) continue;
							item.text_spans = std::move(spans.label);
						}

						if (e.folder)
						{
							item.edit_text = within + e.name + core::preferred_path_sep;
							item.accept_on_enter = true;
							item.score += 1;
						}
						else
						{
							item.edit_text = within + e.name;
							item.action = open_action(app, e.path, -1, -1);
						}

						found.push_back(std::move(item));
					}

					// Folders first, as the browser lists them, until something is typed
					if (query.empty())
						std::ranges::stable_sort(found, [](const completion_item& l, const completion_item& r)
						{
							if (l.accept_on_enter != r.accept_on_enter) return l.accept_on_enter;
							return core::icmp(l.text, r.text) < 0;
						});
					else ui::sort_completions(found);

					r.items.insert(r.items.end(), std::make_move_iterator(found.begin()),
					               std::make_move_iterator(found.end()));
					if (found.empty()) r.message = query.empty() ? "This folder is empty" : "Nothing here matches";
					// Selecting the parent first would make Enter climb
					if (!within.empty() && r.items.size() > 1) r.selected = 1;
					return r;
				};
			}
		};

		// The folders opened before, for Open Recent
		// Text typed for Rethinkify to take: a note for the agent, a project's run command. Enter takes what is typed
		class text_entry_provider final : public ui::completion_provider
		{
			app_state& _app;
			std::string _placeholder;
			std::string _describe;
			std::function<void(app_state&, const std::string&)> _accept;

		public:
			text_entry_provider(app_state& app, std::string placeholder, std::string describe,
			                    std::function<void(app_state&, const std::string&)> accept) :
				_app(app), _placeholder(std::move(placeholder)), _describe(std::move(describe)),
				_accept(std::move(accept))
			{
			}

			[[nodiscard]] std::string placeholder() const override { return _placeholder; }

			completion_job prepare(const completion_query& q) override
			{
				return
					[text = std::string(core::trim(q.text)), describe = _describe, accept = _accept, app = _app.link()]
				{
					completion_results r;
					if (text.empty())
					{
						r.message = describe;
						return r;
					}
					completion_item item;
					item.icon = icon_index::note;
					item.text = text;
					item.description = describe;
					item.action = [app, accept, text]
					{
						reach(app, [&](app_state& a) { accept(a, text); });
					};
					r.items.push_back(std::move(item));
					return r;
				};
			}
		};

		class recent_folders_provider final : public ui::completion_provider
		{
			app_state& _app;

		public:
			explicit recent_folders_provider(app_state& app) : _app(app) {}

			[[nodiscard]] std::string placeholder() const override { return "Open a folder opened before"; }

			completion_job prepare(const completion_query& q) override
			{
				const auto root = _app.root_item() ? _app.root_item()->path : core::file_path{};
				std::vector<core::file_path> folders;
				for (const auto& f : _app.recent_root_folders())
					if (!f.is_empty() && f != root) folders.push_back(f);
				const auto* def = _app.get_commands().find(command_id::file_open_folder);

				return [q, folders = std::move(folders),
				        keys = def ? ui::accelerator_text(*def->command) : std::string{}, app = _app.link()]
				{
					completion_results r;
					const auto query = core::fuzzy::prepare(q.text);

					for (const auto& f : folders)
					{
						completion_item item;
						item.icon = icon_index::folder;
						item.text = std::string(f.name().sv());
						item.description = f.str();
						if (!query.empty())
						{
							core::fuzzy::item_spans spans;
							item.score = core::fuzzy::score_item(query, item.text, item.description, scratch(), &spans,
							                                     core::preferred_path_sep);
							if (item.score <= 0) continue;
							item.text_spans = std::move(spans.label);
							item.description_spans = std::move(spans.description);
						}
						item.action = [app, f]
						{
							reach(app, [&](app_state& a) { a.open_root_folder(f); });
						};
						r.items.push_back(std::move(item));
					}

					if (!query.empty()) ui::sort_completions(r.items);
					else
					{
						// Or another, with the picker
						completion_item item;
						item.icon = icon_index::open_folder;
						item.text = "Open Folder...";
						item.detail = keys;
						item.action = [app]
						{
							reach(app, [&](app_state& a) { a.on_open_folder(); });
						};
						r.items.push_back(std::move(item));
					}
					if (r.items.empty()) r.message = "No folder matches";
					return r;
				};
			}
		};

	}

	size_t file_catalog::bytes() const
	{
		auto total = sizeof(*this) + files.capacity() * sizeof(file_entry) +
		             repositories.capacity() * sizeof(std::string);
		for (const auto& f : files) total += f.relative.capacity() > 15 ? f.relative.capacity() + 1 : 0;
		for (const auto& r : repositories) total += r.capacity() > 15 ? r.capacity() + 1 : 0;
		return total;
	}

	core::file_path file_catalog::path(const file_entry& f) const
	{
		if (core::is_path(f.relative) || root.is_empty()) return core::file_path{f.relative};
		const auto r = root.str();
		return core::file_path{core::is_path_sep(r.back()) ? r + f.relative
		                                                   : r + core::preferred_path_sep + f.relative};
	}

	file_catalog_ptr make_catalog(const index_item_ptr& root, const std::span<const repository> repos)
	{
		auto c = std::make_shared<file_catalog>();
		if (!root) return c;

		c->root = root->path;
		for (const auto& r : repos) c->repositories.push_back(r.name);

		// Taken once, so a file costs one path and no comparison with every repository
		const auto root_text = root->path.str();
		std::vector<std::string> repo_texts;
		for (const auto& r : repos) repo_texts.push_back(r.path.str());

		const auto relative = [&](std::string text)
		{
			if (!core::folder_contains(root_text, text) || text.size() <= root_text.size()) return text;
			auto start = root_text.size();
			while (start < text.size() && core::is_path_sep(text[start])) ++start;
			return text.substr(start);
		};

		// A repository's folder is met on the way down, and everything below it is in it
		const auto walk = [&](const auto& self, const index_item_ptr& folder, const int repo, const bool top) -> void
		{
			for (const auto& child : folder->children)
			{
				if (child->is_deleted) continue;

				if (child->is_folder)
				{
					auto inner = repo;
					const auto text = child->path.str();
					for (size_t i = 0; i < repo_texts.size(); ++i)
						if (core::compare_path_key(repo_texts[i], text) == 0) inner = static_cast<int>(i);
					self(self, child, inner, inner != repo);
					continue;
				}

				file_entry e;
				e.relative = relative(child->path.str());
				e.name = static_cast<uint32_t>(name_offset(e.relative));
				e.repository = static_cast<int16_t>(repo);
				if (top && repo >= 0)
				{
					const auto name = std::string_view(e.relative).substr(e.name);
					e.repository_document = core::icmp(name, "README.md") == 0 || core::icmp(name, "AGENTS.md") == 0;
				}

				c->files.push_back(std::move(e));
			}
		};

		// A folder that is itself the repository holds it from the top
		auto root_repo = -1;
		for (size_t i = 0; i < repo_texts.size(); ++i)
			if (core::compare_path_key(repo_texts[i], root_text) == 0) root_repo = static_cast<int>(i);

		walk(walk, root, root_repo, root_repo >= 0);
		return c;
	}

	position parse_position(const std::string_view text)
	{
		position result;
		result.pattern = text;

		// The digits after the last colon, when that is all that follows it
		const auto take_number = [](std::string_view& rest, int& out)
		{
			const auto colon = rest.find_last_of(':');
			if (colon == std::string_view::npos || colon + 1 >= rest.size()) return false;
			const auto digits = rest.substr(colon + 1);
			auto value = 0;
			const auto r = std::from_chars(digits.data(), digits.data() + digits.size(), value);
			if (r.ec != std::errc{} || r.ptr != digits.data() + digits.size()) return false;
			out = value;
			rest = rest.substr(0, colon);
			return true;
		};

		auto rest = text;
		auto last = 0;
		if (!take_number(rest, last)) return result;

		auto first = 0;
		if (take_number(rest, first))
		{
			result.line = first;
			result.column = last;
		}
		else result.line = last;

		result.pattern = rest;
		return result;
	}

	std::vector<file_match> rank_files(const file_catalog& c, const core::fuzzy::query& q, const size_t limit,
	                                   core::fuzzy::scratch& s, const std::function<bool()>& overtaken)
	{
		std::vector<file_match> found;
		if (q.empty()) return found;

		for (uint32_t i = 0; i < c.files.size(); ++i)
		{
			if ((i & 1023) == 0 && overtaken && overtaken()) return {};

			const auto& f = c.files[i];
			const std::string_view relative = f.relative;
			const auto label = relative.substr(f.name);
			const auto description = f.name > 0 ? relative.substr(0, f.name - 1) : std::string_view{};
			auto score = core::fuzzy::score_item(q, label, description, s, nullptr, core::preferred_path_sep);
			if (score <= 0) continue;

			// A repository's README and AGENTS lead what its name finds
			if (f.repository_document && f.repository >= 0)
			{
				const auto& repo = c.repositories[static_cast<size_t>(f.repository)];
				if (std::ranges::any_of(q.terms, [&](const core::fuzzy::term& t)
				{ return t.text.size() > 1 && core::fuzzy::starts_with_folded(repo, t.text); }))
					score += core::fuzzy::label_prefix_score;
			}

			found.push_back({i, score});
		}

		const auto keep = std::min(limit, found.size());
		std::partial_sort(found.begin(), found.begin() + static_cast<std::ptrdiff_t>(keep), found.end(),
		                  [&](const file_match& l, const file_match& r)
		{
			if (l.score != r.score) return l.score > r.score;
			const auto& a = c.files[l.index].relative;
			const auto& b = c.files[r.index].relative;
			if (a.size() != b.size()) return a.size() < b.size();
			return core::icmp(a, b) < 0;
		});
		found.resize(keep);
		return found;
	}

	completion_results find_files(const completion_query& q, const file_snapshot& s)
	{
		completion_results r;
		const auto at = parse_position(q.text);
		const auto query = core::fuzzy::prepare(at.pattern);
		const auto root = s.catalog ? s.catalog->root : core::file_path{};
		const auto line = at.line > 0 ? at.line - 1 : -1;
		const auto column = at.column > 0 ? at.column - 1 : -1;

		// Nothing typed: where the user has been
		if (query.empty())
		{
			for (const auto& path : s.recent)
			{
				const auto relative = relative_text(root, path);
				auto item = file_item(query, relative, name_offset(relative), 0);
				item.section = "recently opened";
				item.action = open_action(s.app, path, line, column);
				r.items.push_back(std::move(item));
			}

			for (const auto& folder : s.folders)
			{
				completion_item item;
				item.icon = icon_index::folder;
				item.text = std::string(folder.name().sv());
				item.description = folder.str();
				item.section = "recent folders";
				item.action = [app = s.app, folder]
				{
					reach(app, [&](app_state& a) { a.open_root_folder(folder); });
				};
				r.items.push_back(std::move(item));
			}

			// And another, with the picker
			if (s.app)
			{
				completion_item item;
				item.icon = icon_index::open_folder;
				item.text = "Open Folder...";
				item.detail = s.open_folder_keys;
				item.section = "recent folders";
				item.action = [app = s.app]
				{
					reach(app, [&](app_state& a) { a.on_open_folder(); });
				};
				r.items.push_back(std::move(item));
			}

			if (r.items.empty()) r.message = "Type a file's name; ? lists what else the box finds";
			return r;
		}

		// A whole path opens as it is: a file in the editor, a folder as the workspace
		if (auto item = whole_path_item(at.pattern, s.app, line, column))
			r.items.push_back(std::move(*item));

		// The files opened recently that match, then every other that does
		std::vector<std::string> recent_relatives;
		completion_items recent;
		for (const auto& path : s.recent)
		{
			auto relative = relative_text(root, path);
			const auto name_at = name_offset(relative);
			const std::string_view rel = relative;
			const auto score = core::fuzzy::score_item(query, rel.substr(name_at),
			                                           name_at > 0 ? rel.substr(0, name_at - 1) : std::string_view{},
			                                           scratch(), nullptr, core::preferred_path_sep);
			if (score <= 0) continue;
			auto item = file_item(query, relative, name_at, score);
			item.section = "recently opened";
			item.action = open_action(s.app, path, line, column);
			recent.push_back(std::move(item));
			recent_relatives.push_back(std::move(relative));
		}
		ui::sort_completions(recent);
		r.items.insert(r.items.end(), std::make_move_iterator(recent.begin()), std::make_move_iterator(recent.end()));

		if (s.catalog)
		{
			const auto ranked = rank_files(*s.catalog, query, max_file_results + recent_relatives.size(), scratch(),
			                               [&q] { return q.overtaken(); });
			auto shown = 0u;
			for (const auto& m : ranked)
			{
				if (shown >= max_file_results) break;
				const auto& f = s.catalog->files[m.index];
				if (std::ranges::any_of(recent_relatives,
				                        [&](const std::string& rel) { return same_text(rel, f.relative); }))
					continue;
				auto item = file_item(query, f.relative, f.name, m.score);
				// Named only beneath those recently opened, as VS Code does
				if (!recent_relatives.empty()) item.section = "file results";
				item.action = open_action(s.app, s.catalog->path(f), line, column);
				r.items.push_back(std::move(item));
				++shown;
			}
		}

		// A repository the query names, shown in the Files panel with its projects
		for (const auto& repo : s.repositories)
		{
			if (!std::ranges::any_of(query.terms, [&](const core::fuzzy::term& t)
			{ return core::fuzzy::starts_with_folded(repo.name, t.text); }))
				continue;
			completion_item item;
			item.icon = icon_index::repository;
			item.text = repo.name;
			item.description = repo.status;
			item.detail = "show in Files";
			item.section = "repositories";
			core::fuzzy::item_spans spans;
			item.score = core::fuzzy::score_item(query, item.text, {}, scratch(), &spans);
			item.text_spans = std::move(spans.label);
			item.action = [app = s.app, path = repo.path]
			{
				reach(app, [&](app_state& a) { a.show_folder_in_files(path); });
			};
			r.items.push_back(std::move(item));
		}

		if (r.items.empty()) r.message = std::format("No file matches '{}'", at.pattern);
		return r;
	}

	symbol_catalog_ptr make_symbol_catalog(const cpp::index& index)
	{
		auto c = std::make_shared<symbol_catalog>();
		if (index.frozen())
		{
			// Zero-copy: share the immutable CSR snapshot directly!
			c->data = index.frozen();
			return c;
		}

		// Fallback for small unit-test indexes built incrementally via update_file()
		auto f = std::make_shared<cpp::frozen_data>();
		index.for_each_file([&](const uint32_t file, const std::span<const cpp::symbol> syms)
		{
			const uint32_t fid = f->files.id(index.file_path(file));
			for (const auto& s : syms)
			{
				cpp::symbol copy = s;
				copy.file = fid;
				copy.name = f->names.id(index.name_of(s));
				copy.scope = f->names.id(index.scope_of(s));
				f->symbols.push_back(copy);
			}
		});
		const size_t n_names = f->names.size();
		f->name_offsets.assign(n_names + 1, 0);
		for (const auto& s : f->symbols)
			if (s.name < n_names) ++f->name_offsets[s.name + 1];
		for (size_t i = 1; i <= n_names; ++i) f->name_offsets[i] += f->name_offsets[i - 1];
		f->name_indices.resize(f->symbols.size());
		std::vector<uint32_t> write_pos = f->name_offsets;
		for (uint32_t si = 0; si < static_cast<uint32_t>(f->symbols.size()); ++si)
		{
			const uint32_t nid = f->symbols[si].name;
			if (nid < n_names) f->name_indices[write_pos[nid]++] = si;
		}
		c->data = std::move(f);
		return c;
	}

	std::vector<symbol_entry> markdown_headings(const std::vector<std::string>& lines)
	{
		static constexpr std::string_view levels[] = {"H1", "H2", "H3", "H4", "H5", "H6"};
		std::vector<symbol_entry> result;
		std::string_view fence;

		for (size_t i = 0; i < lines.size(); ++i)
		{
			std::string_view line = lines[i];
			auto indent = 0;
			while (indent < 4 && !line.empty() && line.front() == ' ')
			{
				line.remove_prefix(1);
				++indent;
			}
			if (indent >= 4) continue;

			// Nothing inside fenced code is a heading
			if (line.starts_with("```") || line.starts_with("~~~"))
			{
				const auto marker = line.substr(0, 3);
				if (fence.empty()) fence = marker;
				else if (marker == fence) fence = {};
				continue;
			}
			if (!fence.empty()) continue;

			size_t level = 0;
			while (level < line.size() && line[level] == '#') ++level;
			if (level == 0 || level > 6 || (level < line.size() && line[level] != ' ' && line[level] != '\t')) continue;

			auto text = line.substr(level);
			while (!text.empty() && (text.front() == ' ' || text.front() == '\t')) text.remove_prefix(1);
			while (!text.empty() && (text.back() == ' ' || text.back() == '#')) text.remove_suffix(1);
			if (text.empty()) continue;

			symbol_entry e;
			e.name = text;
			e.kind = levels[level - 1];
			e.line = static_cast<int>(i);
			e.column = static_cast<int>(text.data() - lines[i].data());
			e.length = static_cast<int>(text.size());
			result.push_back(std::move(e));
		}

		return result;
	}

	bool matches_case(const std::string_view text)
	{
		return std::ranges::any_of(text, [](const char c) { return c >= 'A' && c <= 'Z'; });
	}

	std::vector<text_match> find_text(const std::span<const std::string> lines, const std::string_view text,
	                                  const size_t limit)
	{
		std::vector<text_match> result;
		if (text.empty()) return result;
		const auto match_case = matches_case(text);

		for (size_t i = 0; i < lines.size() && result.size() < limit; ++i)
		{
			const std::string_view line = lines[i];
			size_t from = 0;
			while (from < line.size() && result.size() < limit)
			{
				const auto at = find_in_text(line.substr(from), text, match_case);
				if (at == std::string_view::npos) break;
				const auto column = from + at;
				result.push_back({static_cast<int>(i), static_cast<int>(column), static_cast<int>(text.size())});
				from = column + std::max<size_t>(1, text.size());
			}
		}
		return result;
	}

	int next_match(const std::span<const text_match> matches, const text_selection& selection, const bool forward)
	{
		if (matches.empty()) return -1;
		const auto s = selection.normalize();
		const auto before = [](const text_match& m, const text_location& at)
		{
			return m.line < at.y || (m.line == at.y && m.column < at.x);
		};

		// After the selection's end; going back, the last that starts before its start
		if (forward)
		{
			for (size_t i = 0; i < matches.size(); ++i)
				if (!before(matches[i], s.end)) return static_cast<int>(i);
			return 0;
		}
		for (auto i = static_cast<int>(matches.size()) - 1; i >= 0; --i)
			if (before(matches[static_cast<size_t>(i)], s.start)) return i;
		return static_cast<int>(matches.size()) - 1;
	}

	std::shared_ptr<ui::completion_router> make_router(app_state& app)
	{
		auto router = std::make_shared<ui::completion_router>();
		router->default_route("Go to File", std::make_shared<files_provider>(app), icon_index::document);
		router->add(">", "Show and Run Commands", std::make_shared<commands_provider>(app), icon_index::command);
		router->add(":", "Go to Line", std::make_shared<line_provider>(app), icon_index::go_to_line);
		router->add("@", "Go to Symbol in File", std::make_shared<symbol_provider>(app), icon_index::symbol);
		router->add("#", "Go to Symbol in Workspace", std::make_shared<workspace_symbol_provider>(app),
		            icon_index::workspace_symbol);
		router->add("/", "Find in the Document", std::make_shared<find_provider>(app), icon_index::find);
		router->add("%", "Search for Text in Files", std::make_shared<text_search_provider>(app),
		            icon_index::text_search);
		router->help("?", "Help", icon_index::help);
		return router;
	}

	ui::completion_provider_ptr folder_pick(app_state& app, const core::file_path& folder)
	{
		return std::make_shared<folder_provider>(app, folder);
	}

	ui::completion_provider_ptr recent_folders(app_state& app)
	{
		return std::make_shared<recent_folders_provider>(app);
	}

	ui::completion_provider_ptr text_entry(app_state& app, std::string placeholder, std::string describe,
	                                       std::function<void(app_state&, const std::string&)> accept)
	{
		return std::make_shared<text_entry_provider>(app, std::move(placeholder), std::move(describe),
		                                             std::move(accept));
	}

	completion_results find_workspace_symbols(const completion_query& q, const symbol_catalog& catalog,
	                                          const core::file_path& root, const app_link& app)
	{
		completion_results r;
		if (!catalog.data) return r;
		const auto& data = *catalog.data;

		const auto query = core::fuzzy::prepare(q.text);
		if (query.empty())
		{
			r.message = std::format("Type the name of one of {} workspace declarations", data.symbols.size());
			return r;
		}

		struct found
		{
			uint32_t index;
			int score;
		};
		std::vector<found> matches;
		auto& s = scratch();

		// Score each distinct symbol name ONCE via CSR name_offsets instead of re-scoring duplicates across files!
		const uint32_t n_names = static_cast<uint32_t>(data.names.size());
		const bool has_csr = data.name_offsets.size() == static_cast<size_t>(n_names) + 1;
		if (has_csr)
		{
			for (uint32_t nid = 1; nid < n_names; ++nid)
			{
				if ((nid & 4095) == 0 && q.overtaken()) return r;
				const uint32_t lo = data.name_offsets[nid];
				const uint32_t hi = data.name_offsets[nid + 1];
				if (lo == hi) continue;
				if (const auto score = core::fuzzy::score_item(query, data.names.text(nid), {}, s); score > 0)
				{
					for (uint32_t k = lo; k < hi; ++k)
					{
						const uint32_t si = data.name_indices[k];
						const bool def = (data.symbols[si].flags & cpp::symbol_flag::definition) != 0;
						matches.push_back({si, score * 2 + (def ? 1 : 0)});
					}
				}
			}
		}
		else
		{
			for (uint32_t i = 0; i < data.symbols.size(); ++i)
			{
				if ((i & 4095) == 0 && q.overtaken()) return r;
				const auto& e = data.symbols[i];
				if (const auto score = core::fuzzy::score_item(query, data.names.text(e.name), {}, s); score > 0)
				{
					const bool def = (e.flags & cpp::symbol_flag::definition) != 0;
					matches.push_back({i, score * 2 + (def ? 1 : 0)});
				}
			}
		}

		const auto keep = std::min(matches.size(), max_symbol_results);
		std::partial_sort(matches.begin(), matches.begin() + static_cast<std::ptrdiff_t>(keep), matches.end(),
		                  [&](const found& l, const found& rr)
		{
			if (l.score != rr.score) return l.score > rr.score;
			return data.names.text(data.symbols[l.index].name).size() <
			       data.names.text(data.symbols[rr.index].name).size();
		});
		matches.resize(keep);

		for (const auto& m : matches)
		{
			const auto& e = data.symbols[m.index];
			const auto path = core::file_path{data.files.text(e.file)};
			const auto scope = data.names.text(e.scope);
			completion_item item;
			item.icon = icon_index::symbol;
			item.text = std::string(data.names.text(e.name));
			item.description = scope.empty() ? relative_text(root, path)
			                                 : std::format("{} {} {}", scope, em_dash, relative_text(root, path));
			item.detail = cpp::to_string(e.kind);
			item.score = m.score;
			item.edit_text = "#" + item.text;
			core::fuzzy::item_spans spans;
			(void)core::fuzzy::score_item(query, item.text, {}, s, &spans);
			item.text_spans = std::move(spans.label);
			item.action = [app, path, line = static_cast<int>(e.line), column = static_cast<int>(e.column),
			               length = static_cast<int>(item.text.size())]
			{
				reach(app, [&](app_state& a) { a.open_location(path, line, column, length); });
			};
			r.items.push_back(std::move(item));
		}

		if (r.items.empty()) r.message = std::format("No declaration matches '{}'", q.text);
		return r;
	}

	int run_benchmark(const std::string_view folder)
	{
		using clock = std::chrono::steady_clock;
		const auto ms = [](const clock::duration d)
		{
			return std::chrono::duration<double, std::milli>(d).count();
		};
		const auto memory = []
		{
			platform::memory_usage_t m;
			return platform::memory_usage(m) ? m.working_set : int64_t{0};
		};
		const auto print = [](const std::string& text)
		{
			platform::write_stdout(text);
		};

		const auto root = folder.empty() ? core::file_path{platform::current_directory().text().sv()}
		                                 : core::file_path{folder};
		print(std::format("Folder: {}\n", root.str()));

		const auto memory_before = memory();
		auto started = clock::now();
		const auto tree = app_state::load_index(root, {});
		const auto index_ms = ms(clock::now() - started);
		const auto repos = workspace::find_repositories(root);

		size_t files = 0;
		size_t folders = 0;
		std::vector<std::string> lazy;
		const auto count = [&](const auto& self, const index_item_ptr& item) -> void
		{
			for (const auto& child : item->children)
			{
				if (!child->is_folder) ++files;
				else
				{
					++folders;
					if (child->lazy) lazy.push_back(child->name);
					self(self, child);
				}
			}
		};
		count(count, tree);

		started = clock::now();
		const auto catalog = make_catalog(tree, repos);
		const auto catalog_ms = ms(clock::now() - started);
		const auto memory_after = memory();

		const auto shape = workspace::is_workspace(root) ? std::format("Workspace of {} repositories", repos.size())
		                   : repos.empty()               ? std::string("Not a repository")
		                                                 : std::string("A repository");
		print(std::format("{}{}\n", shape,
		                  lazy.empty()
		                      ? std::string{}
		                      : ", listed when opened: " + join(lazy, [](const std::string& s) { return s; }, ", ")));
		print(std::format("Index: {} files in {} folders in {:.1f} ms\n", files, folders, index_ms));
		print(std::format("Quick open catalog: {} files, {} KB, taken in {:.2f} ms\n", catalog->files.size(),
		                  catalog->bytes() / 1024, catalog_ms));
		print(std::format("Working set: {} MB before indexing, {} MB after\n", memory_before / (1024 * 1024),
		                  memory_after / (1024 * 1024)));

		// What one keystroke costs: the files provider's whole job, ranking, highlights and items, over and over
		const auto time_query = [&](const std::string_view text, const auto& job)
		{
			std::vector<double> times;
			completion_results last;
			for (int i = 0; i < 25; ++i)
			{
				const auto t = clock::now();
				last = job(text);
				times.push_back(ms(clock::now() - t));
			}
			std::ranges::sort(times);
			const auto& top = last.items.empty() ? completion_item{} : last.items.front();
			const auto first = last.items.empty()        ? std::string("(none)")
			                   : top.description.empty() ? top.text
			                                             : std::format("{} in {}", top.text, top.description);
			print(std::format("  {:<22} {:>6.2f} ms median {:>6.2f} ms max  {:>3} results, first {}\n",
			                  std::format("'{}'", text), times[times.size() / 2], times.back(), last.items.size(),
			                  first));
		};

		file_snapshot snapshot;
		snapshot.catalog = catalog;
		print("Quick open, per keystroke:\n");
		for (const auto text : {"a", "app.cpp", "readme", "libdesktop readme", "rethinkify", "appst", "ui/app", "cmakelists",
		                        "cmake_project.cpp:42"})
			time_query(text, [&](const std::string_view t)
			{
				completion_query q;
				q.text = t;
				return find_files(q, snapshot);
			});

		// The C/C++ index, as the folder's sources are parsed on a worker, and '#' over it
		std::vector<core::file_path> sources;
		const auto collect = [&](const auto& self, const index_item_ptr& item) -> void
		{
			if (!item->is_folder && app_state::is_indexable_source(item->path.str())) sources.push_back(item->path);
			for (const auto& child : item->children) self(self, child);
		};
		collect(collect, tree);

		started = clock::now();
		const auto built = cpp::index::build_parallel(sources, app_state::max_indexed_source_size, nullptr, true);
		const auto& index = *built.cpp;
		const auto parse_ms = ms(clock::now() - started);
		started = clock::now();
		const auto symbols = make_symbol_catalog(index);
		const auto symbols_ms = ms(clock::now() - started);
		const double mb = static_cast<double>(built.total_bytes) / (1024.0 * 1024.0);
		const double mb_s = built.io_parse_ms > 0.0 ? mb / (built.io_parse_ms / 1000.0) : 0.0;
		print(std::format("Code index: {} declarations in {} sources ({:.1f} MB), total {:.0f} ms "
		                  "[io+parse {:.0f} ms ({:.0f} MB/s), merge {:.0f} ms, reverse {:.0f} ms]; "
		                  "symbol CSR {} KB (zero-copy '#' {:.2f} ms); reverse index: {} idents, {} trigrams ({} KB)\n",
		                  index.symbol_count(), sources.size(), mb, parse_ms, built.io_parse_ms, mb_s, built.merge_ms,
		                  built.reverse_ms, index.byte_size() / 1024, symbols_ms,
		                  built.reverse ? built.reverse->ident_term_count() : 0u,
		                  built.reverse ? built.reverse->trigram_term_count() : 0u,
		                  built.reverse ? built.reverse->byte_size() / 1024 : 0u));
		print(std::format("Working set with the C/C++ index, reverse index and catalogs: {} MB\n",
		                  memory() / (1024 * 1024)));
		print("Workspace symbols, per keystroke:\n");
		for (const auto text : {"app_state", "make_edit", "title_bar", "complet"})
			time_query(text, [&](const std::string_view t)
			{
				completion_query q;
				q.text = t;
				return find_workspace_symbols(q, *symbols, root, {});
			});

		// Benchmark O(hits) reverse-indexed lexical Find References + trigram substring narrowing
		std::string sample_sym;
		if (symbols->data && !symbols->data->symbols.empty())
		{
			const auto name_id = symbols->data->symbols[symbols->data->symbols.size() / 3].name;
			sample_sym = std::string(symbols->data->names.text(name_id));
		}
		if (!sample_sym.empty())
		{
			started = clock::now();
			const auto refs = cpp::find_references_fast(sample_sym, built.reverse, {}, {}, {}, built.cpp);
			const auto refs_ms = ms(clock::now() - started);
			print(std::format("Reverse-indexed references ('{}'): {} matches across {} sources in {:.2f} ms\n",
			                  sample_sym, refs.matches.size(), sources.size(), refs_ms));
			if (built.reverse && sample_sym.size() >= 3)
			{
				started = clock::now();
				const auto cands = built.reverse->candidate_files_for_substring(sample_sym);
				const auto tri_ms = ms(clock::now() - started);
				print(std::format("Trigram narrowing ('{}'): {} candidate files out of {} in {:.3f} ms\n", sample_sym,
				                  cands ? cands->size() : sources.size(), sources.size(), tri_ms));
			}
		}

		// Benchmark Explore model build + detail-culled squarified treemap layout
		started = clock::now();
		explore::build_request ereq;
		ereq.root_path = root;
		ereq.root_name = std::string(root.name().sv());
		ereq.cpp_index = built.cpp;
		ereq.today = code::today_day();
		const auto snap_files = [&](const auto& self, const index_item_ptr& n, const std::string& pref) -> void
		{
			for (const auto& ch : n->children)
			{
				const auto rel = pref.empty() ? ch->name : std::format("{}/{}", pref, ch->name);
				if (ch->is_folder) self(self, ch, rel);
				else ereq.files.push_back({ch->path, rel, ch->name, ch->file_size, ch->modified_time});
			}
		};
		snap_files(snap_files, tree, {});
		for (const auto& r : repos) ereq.repos.push_back({r.path, r.name, r.git, r.status, r.status_known, {}, {}, {}});
		const auto em = explore::build_model(ereq);
		const auto explore_ms = ms(clock::now() - started);
		started = clock::now();
		const auto tiles = explore::layout_treemap(*em, 0, {0, 0, 700, 680}, 18, 4);
		const auto treemap_ms = ms(clock::now() - started);
		print(std::format("Explore model: {} files, {} include edges, {} hotspots built in {:.1f} ms; treemap ({} "
		                  "tiles) in {:.2f} ms\n",
		                  em->files.size(), em->total_include_edges, em->hotspots.size(), explore_ms, tiles.size(),
		                  treemap_ms));

		return 0;
	}
}
