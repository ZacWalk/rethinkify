// app_explore.cpp — Explore mode (F4), the sidebar's overview, read-only git history, lexical references, sticky
// scope, the symbol-level diff outline, the minimap's review markers and Go to Test.

#include "pch.h"

#include "app_state.h"
#include "view_doc_edit.h"
#include "view_list_changes.h"
#include "view_list_files.h"
#include "view_list_search.h"

namespace
{
	std::string normalized_fwd(std::string_view p)
	{
		std::string s(p);
		std::ranges::replace(s, '\\', '/');
		return s;
	}

	void collect_files_snapshot(const index_item_ptr& node, const std::string& prefix,
	                            std::vector<explore::build_request::file_snap>& out)
	{
		if (!node || node->is_deleted) return;
		for (const auto& ch : node->children)
		{
			if (!ch || ch->is_deleted) continue;
			const auto rel = prefix.empty() ? ch->name : std::format("{}/{}", prefix, ch->name);
			if (ch->is_folder) collect_files_snapshot(ch, rel, out);
			else out.push_back({ch->path, rel, ch->name, ch->file_size, ch->modified_time});
		}
	}

	void collect_all_file_paths(const index_item_ptr& node, std::vector<core::file_path>& out)
	{
		if (!node || node->is_deleted) return;
		for (const auto& ch : node->children)
		{
			if (!ch || ch->is_deleted) continue;
			if (ch->is_folder) collect_all_file_paths(ch, out);
			else out.push_back(ch->path);
		}
	}

	void collect_open_reference_inputs(const index_item_ptr& node, const core::file_path& active_path,
	                                   const core::file_path& active_repo, std::vector<cpp::reference_file_input>& out)
	{
		if (!node || node->is_deleted) return;
		for (const auto& ch : node->children)
		{
			if (!ch || ch->is_deleted) continue;
			if (ch->is_folder)
			{
				collect_open_reference_inputs(ch, active_path, active_repo, out);
				continue;
			}
			if (!ch->doc || ch->doc->is_truncated() || !app_state::is_indexable_source(ch->path.str())) continue;
			cpp::reference_file_input inp;
			inp.path = ch->path;
			inp.rank = ch->path == active_path
			               ? 0
			               : (!active_repo.is_empty() && workspace::contains(active_repo, ch->path) ? 1 : 2);
			for (const auto& l : app_state::snapshot_document_lines(*ch->doc))
			{
				inp.open_text += l;
				inp.open_text += '\n';
			}
			out.push_back(std::move(inp));
		}
	}

	void collect_reference_inputs(const index_item_ptr& node, const core::file_path& active_path,
	                              const core::file_path& active_repo, std::vector<cpp::reference_file_input>& out)
	{
		if (!node || node->is_deleted) return;
		for (const auto& ch : node->children)
		{
			if (!ch || ch->is_deleted) continue;
			if (ch->is_folder)
			{
				collect_reference_inputs(ch, active_path, active_repo, out);
				continue;
			}
			if (!app_state::is_indexable_source(ch->path.str())) continue;

			cpp::reference_file_input inp;
			inp.path = ch->path;
			if (ch->path == active_path) inp.rank = 0;
			else if (!active_repo.is_empty() && workspace::contains(active_repo, ch->path)) inp.rank = 1;
			else inp.rank = 2;

			if (ch->doc && !ch->doc->is_truncated())
			{
				auto lines = app_state::snapshot_document_lines(*ch->doc);
				for (const auto& l : lines)
				{
					inp.open_text += l;
					inp.open_text += '\n';
				}
			}
			out.push_back(std::move(inp));
		}
	}

	void clear_search_results_recursive(const index_item_ptr& item)
	{
		if (!item) return;
		item->search_results.clear();
		for (const auto& ch : item->children) clear_search_results_recursive(ch);
	}
}

void app_state::make_explore_view()
{
	if (_explore_view) return;
	_explore_view = std::make_unique<explore_view>(*this);
	// Each way out of Explore remembers it as it was, for Back; what opens a document is asked while Explore still
	// shows, so the document's own remembering finds the same place and adds nothing
	_explore_view->on_close = [this]
	{
		record_location();
		show_explore(false);
	};
	_explore_view->on_open_file = [this](const core::file_path& path, const uint32_t line)
	{
		record_location();
		if (line > 0) open_location(path, static_cast<int>(line) - 1, 0);
		else open_location(path);
		show_explore(false);
	};
	_explore_view->on_open_diff = [this](const core::file_path& path)
	{
		record_location();
		if (const auto item = find_item_recursively(root_item(), path)) show_changes(item);
		else open_location(path);
		show_explore(false);
	};
	_explore_view->on_open_changes_panel = [this]
	{
		record_location();
		show_explore(false);
		set_changes_panel(true);
	};
	_explore_view->on_select_day_range = [this](const uint32_t first_day, const uint32_t last_day)
	{
		record_location();
		show_explore(false);
		filter_sidebar_by_day_range(first_day, last_day);
	};
	_explore_view->on_navigate = [this]
	{
		record_location();
	};
	_explore_view->on_zoom_repo = [this](const core::file_path& repo_path)
	{
		if (const auto* r = find_repository(repo_path); r && r->git)
		{
			if (!r->status_known) refresh_git(r->path);
			if (!r->history_known) refresh_git_history(r->path);
		}
	};
	_explore_view->on_focus_dep_file = [this](const core::file_path& file_path)
	{
		record_location();
		_explore_focus_file = file_path;
		if (_explore_view)
		{
			_explore_view->set_lens(explore::lens::dependencies);
			_explore_view->set_dep_scope(explore::dep_scope::active_file);
		}
		rebuild_explore_model();
	};
	_explore_view->on_state_changed = [this]
	{
		sync_sidebar_nav();
		update_breadcrumbs();
		update_status();
	};
	_explore_view->on_hover_changed = [this]
	{
		update_status();
	};
	_explore_view->on_trends_needed = [this]
	{
		refresh_trends();
	};
	_explore_view->set_trends(_trends_total, _trends_building);
}

// Explore opened or closed is a move of its own, which Back undoes
void app_state::toggle_explore()
{
	record_location();
	show_explore(!_explore_shown);
}

void app_state::show_explore(const bool show)
{
	if (_explore_shown == show) return;
	_explore_shown = show;
	if (!show) _explore_focus_file = {};
	if (show)
	{
		make_explore_view();
		// Kick off read-only git history for repos that haven't loaded it yet (for mega-workspaces > 20 repos,
		// prioritize active repo + repos with uncommitted changes, capped to 20 per open so disk I/O stays crisp).
		size_t queued = 0;
		const auto* active_repo = target_repository();
		if (active_repo && active_repo->git && !active_repo->history_known)
		{
			refresh_git_history(active_repo->path);
			++queued;
		}
		for (const auto& r : _repos)
		{
			if (queued >= 20) break;
			if (!r.git || r.history_known || (active_repo && r.path == active_repo->path)) continue;
			if (_repos.size() <= 20 || (r.status_known && r.status.changes() > 0))
			{
				refresh_git_history(r.path);
				++queued;
			}
		}
		rebuild_explore_model();
	}
	sync_root_content();
	sync_sidebar_nav();
	update_breadcrumbs();
	sync_status_bar_layout(true);
	update_status();
	if (_frame) _frame->layout();
	if (show) set_focus(view_focus::explore);
	else set_focus(view_focus::text);
	refresh_bar_states();
	invalidate(invalid::windows);
}

void app_state::set_sidebar_overview_visible(const bool visible)
{
	_sidebar_overview_visible = visible;
	if (_files_view) _files_view->set_overview_visible(visible);
	if (visible) invalidate(invalid::sidebar_overview);
	refresh_bar_states();
}

void app_state::refresh_git_history(const core::file_path& repo)
{
	const auto any = std::ranges::any_of(_repos, [](const repository& r) { return r.git; });
	if (!any) return;

	if (!_git_history)
	{
		if (!_git_searched)
		{
			_git_searched = true;
			_git_path = platform::find_executable("git");
		}
		if (_git_path.is_empty()) return;

		_git_history = std::make_unique<git::history_runner>();
		_git_history->spawn = spawn_git;
		_git_history->git = _git_path;
		_git_history->on_history = [this](const core::file_path& path, std::optional<git::repo_history> h)
		{
			on_git_history(path, std::move(h));
		};
	}

	for (const auto& r : _repos)
		if (r.git && (repo.is_empty() || r.path == repo)) _git_history->queue(r.path, r.name);
}

void app_state::on_git_history(const core::file_path& repo, std::optional<git::repo_history> history)
{
	auto* r = find_repository(repo);
	if (!r) return;

	r->history_known = true;
	if (history) r->history = std::make_shared<const git::repo_history>(std::move(*history));
	else r->history.reset();

	invalidate(invalid::sidebar_overview | invalid::explore_model);
}

void app_state::refresh_sidebar_overview()
{
	if (!_files_view) return;

	sidebar_overview_data data;
	data.today = code::today_day();
	data.generation = ++_sidebar_overview_gen;

	// The map's health, as the code's size in each band and three honest summaries
	if (const auto& m = _latest_explore_model)
	{
		data.model = m;
		data.has_health = true;
		data.mean_health = m->avg_health;
		data.line_health = m->line_weighted_health;
		data.hotspot_health = m->hotspot_health;
		for (const auto& f : m->files)
			if (code::is_code_category(f.cat) && !f.is_generated)
				data.band_bytes[static_cast<size_t>(sidebar_overview::health_band(f.health_score))] += f.bytes;
		if (m->worst_file >= 0)
		{
			const auto& worst = m->files[static_cast<size_t>(m->worst_file)];
			data.worst_name = worst.name;
			data.worst_health = worst.health_score;
		}
	}

	// Eight weeks of activity, a day at a time, from git's history; the files' times where there is none
	constexpr uint32_t days_shown = 56;
	const auto first_day = data.today >= days_shown - 1 ? data.today - (days_shown - 1) : 0;
	data.days.resize(days_shown);
	for (uint32_t i = 0; i < days_shown; ++i) data.days[i].day = first_day + i;
	bool any_history = false;
	for (const auto& r : _repos)
	{
		if (!r.history) continue;
		any_history = true;
		for (const auto& d : r.history->days)
		{
			if (d.day < first_day || d.day > data.today) continue;
			auto& slot = data.days[d.day - first_day];
			slot.commits += d.commits;
			slot.added += d.added;
			slot.removed += d.removed;
			slot.files += d.files_touched;
		}
	}
	if (!any_history)
		for (const auto& b : code::collect_workspace_stats(root_item()).mtime_days)
			if (b.day >= first_day && b.day <= data.today) data.days[b.day - first_day].files += b.files;

	// What the review has left, and what it found there
	if (_review)
	{
		for (const auto& f : _review->files)
		{
			if (is_file_reviewed(f.path)) continue;
			++data.to_review;
			data.findings += f.warnings + f.cautions;
		}
	}
	data.since_checkpoint = _checkpoint.has_value();

	// The projects, each with its repository's branch and changes where it is the repository's own
	const auto current = document_project();
	for (size_t i = 0; i < _projects.size(); ++i)
	{
		const auto& p = _projects[i];
		sidebar_project_row row;
		row.name = p.name;
		row.kind = std::string(projects::kind_name(p.type));
		const auto override_it = _run_overrides.find(p.folder.str());
		row.detail = override_it != _run_overrides.end() ? override_it->second : !p.run.empty() ? p.run : p.detail;
		row.can_run = !p.run.empty() || override_it != _run_overrides.end();
		row.current = static_cast<int>(i) == current;
		row.depth = p.depth;
		if (const auto* r = repository_of(p.folder); r && r->status_known && r->path == p.folder)
		{
			row.branch = r->status.branch;
			row.changes = r->status.changes();
		}
		data.projects.push_back(std::move(row));
	}
	data.projects_expanded = _projects_expanded;

	_files_view->set_overview_visible(_sidebar_overview_visible);
	_files_view->set_overview_data(std::move(data));
}

void app_state::rebuild_explore_model()
{
	if (!root_item() || root_item()->path.is_empty()) return;

	const auto generation = ++_explore_generation;
	explore::build_request req;
	req.root_path = root_item()->path;
	req.root_name = root_item()->name;
	req.active_file = !_explore_focus_file.is_empty() ? _explore_focus_file
	                                                  : (active_item() ? active_item()->path : core::file_path{});
	req.cpp_index = _cpp_index;
	for (const auto& [path, hash] : _reviewed_files) req.reviewed_paths.insert(path);
	if (_review)
	{
		req.review_known = true;
		req.review_changes.reserve(_review->files.size());
		for (const auto& f : _review->files)
		{
			req.review_changes.push_back({normalized_fwd(f.path.str()), f.report.added_lines, f.report.removed_lines,
			                              f.report.complexity_delta, static_cast<uint16_t>(f.report.signals.size()),
			                              static_cast<uint8_t>(f.worst)});
		}
	}
	for (const auto& [path_str, syms] : _changed_file_symbols)
	{
		auto& names = req.changed_symbols_by_path[normalized_fwd(path_str)];
		names.reserve(syms.size());
		for (const auto& s : syms) names.push_back(s.name);
	}
	req.today = code::today_day();

	collect_files_snapshot(root_item(), {}, req.files);
	req.repos.reserve(_repos.size());
	for (auto& r : _repos)
	{
		// The Targets graph and include edges read what a configure wrote, kept until the presets change
		workspace::load_cmake(r);
		explore::build_request::repo_snap rs;
		rs.path = r.path;
		rs.name = r.name;
		rs.git = r.git;
		rs.status = r.status;
		rs.status_known = r.status_known;
		rs.history = r.history;
		rs.targets = r.cmake_project.targets;
		rs.include_dirs = r.cmake_project.include_dirs;
		req.repos.push_back(std::move(rs));
	}

	_explore_building = true;
	in_background([req = std::move(req)]() { return explore::build_model(req); },
	              [this, generation](explore::model_ptr built)
	{
		if (generation != _explore_generation) return;
		_explore_building = false;
		_latest_explore_model = built;
		if (_explore_view) _explore_view->set_model(std::move(built));
		refresh_sidebar_overview();
		refresh_bar_states(true);
		invalidate(invalid::windows | invalid::changes_populate | invalid::sidebar_overview);
	});
}

void app_state::filter_sidebar_by_day(const uint32_t day)
{
	filter_sidebar_by_day_range(day, day);
}

void app_state::filter_sidebar_by_day_range(const uint32_t first_day, const uint32_t last_day)
{
	if (!_files_view) return;
	if (first_day == 0 || last_day == 0)
	{
		auto f = _files_view->filter();
		f.day = 0;
		f.git_day_paths.clear();
		_files_view->set_filter(std::move(f));
		return;
	}

	const uint32_t lo = std::min(first_day, last_day);
	const uint32_t hi = std::max(first_day, last_day);

	code::sidebar_filter filter = _files_view->filter();
	filter.day = hi;
	filter.git_day_paths.clear();

	for (const auto& r : _repos)
	{
		if (!r.history) continue;
		auto prefix = normalized_fwd(r.path.str());
		if (!prefix.empty() && prefix.back() != '/') prefix.push_back('/');
		for (const auto& c : r.history->commits)
		{
			if (c.day < lo || c.day > hi) continue;
			for (uint32_t ti = 0; ti < c.touch_count; ++ti)
			{
				const auto pid = r.history->touches[c.first_touch + ti].path_id;
				if (pid < r.history->paths.size()) filter.git_day_paths.insert(prefix + r.history->paths[pid]);
			}
		}
	}

	// Switch left pane back to folder browser so the filtered files are immediately visible
	if (is_search(get_mode())) set_mode(with_search(get_mode(), false));
	if (_changes_panel) set_changes_panel(false);
	_files_view->set_filter(std::move(filter));
	if (lo != hi)
		set_message(std::format("Filtered files touched {} \xE2\x80\x93 {} (Escape to clear).",
		                        code::format_short_day(lo), code::format_short_day(hi)));
}

void app_state::toggle_file_reviewed(const core::file_path& path)
{
	if (path.is_empty()) return;
	const auto key = normalized_fwd(path.str());
	// The text reviewed is remembered, so the agent changing the file again puts it back in the queue
	const auto* entry = review_entry(path);
	const bool now_reviewed = !is_file_reviewed(path);
	if (now_reviewed) _reviewed_files[key] = entry ? entry->text_hash : 0;
	else _reviewed_files.erase(key);
	set_message(std::format("{} {} as reviewed.", now_reviewed ? "Marked" : "Unmarked", path.name().sv()));
	invalidate(invalid::changes_populate | invalid::explore_model | invalid::sidebar_overview);
	update_bars();
}

bool app_state::is_file_reviewed(const core::file_path& path) const
{
	if (path.is_empty()) return false;
	const auto it = _reviewed_files.find(normalized_fwd(path.str()));
	if (it == _reviewed_files.end()) return false;
	// A file changed again since it was marked is back in the queue
	const auto* entry = review_entry(path);
	return !entry || entry->text_hash == it->second;
}

void app_state::find_references_at_caret()
{
	if (!can_navigate_cpp()) return;
	const auto [name, line, start] = name_at_caret();
	if (name.empty())
	{
		set_message("Place the caret on a C/C++ symbol name to find references.");
		return;
	}
	find_references_for(name);
}

void app_state::find_references_for(const std::string_view name)
{
	if (name.empty() || !root_item()) return;
	const auto active = active_item();
	const auto active_path = active ? active->path : core::file_path{};
	const auto repo_idx = workspace::repository_of(_repos, active_path);
	const auto active_repo = repo_idx >= 0 ? _repos[static_cast<size_t>(repo_idx)].path : core::file_path{};

	std::vector<cpp::reference_file_input> inputs;
	const bool use_fast = _reverse_index != nullptr && name.size() >= 2;
	if (use_fast) collect_open_reference_inputs(root_item(), active_path, active_repo, inputs);
	else collect_reference_inputs(root_item(), active_path, active_repo, inputs);
	const auto gen = ++(*_refs_generation);
	auto index_snap = _cpp_index;
	auto rev_snap = _reverse_index;
	auto cancel = _refs_generation;
	std::string query(name);

	set_message(std::format("Finding references to '{}'...", query));
	in_background(
		[query, inputs = std::move(inputs), index_snap = std::move(index_snap), rev_snap = std::move(rev_snap),
	     active_path, active_repo, use_fast, cancel, gen]() mutable
	{
		if (use_fast)
			return cpp::find_references_fast(query, rev_snap, std::move(inputs), active_path, active_repo, index_snap,
			                                 cancel.get(), gen);
		return cpp::find_references(query, std::move(inputs), index_snap, nullptr, cancel.get(), gen);
	},
		[this, gen](cpp::reference_results res)
	{
		if (gen != _refs_generation->load() || !root_item()) return;

		clear_search_results_recursive(root_item());
		std::unordered_map<std::string, index_item_ptr, core::ihash, core::ieq> by_path;
		const auto map_all = [&](const auto& self, const index_item_ptr& n) -> void
		{
			if (!n || n->is_deleted) return;
			if (!n->is_folder) by_path.emplace(n->path.str(), n);
			for (const auto& c : n->children) self(self, c);
		};
		map_all(map_all, root_item());

		for (const auto& m : res.matches)
		{
			const auto it = by_path.find(m.file.str());
			if (it == by_path.end()) continue;
			search_result sr;
			if (!m.enclosing_symbol.empty())
			{
				const auto prefix = std::format("[{}] ", m.enclosing_symbol);
				sr.line_text = prefix + m.line_text;
				sr.text_match_start = static_cast<int>(prefix.size()) + m.line_match_pos;
			}
			else
			{
				sr.line_text = m.line_text;
				sr.text_match_start = m.line_match_pos;
			}
			sr.line_number = m.line;
			sr.line_match_pos = m.column;
			sr.text_match_length = m.length;
			it->second->search_results.push_back(std::move(sr));
		}

		_pending_search_text = res.symbol_name;
		if (_changes_panel) set_changes_panel(false);
		if (!is_search(get_mode())) set_mode(with_search(get_mode(), true));
		if (_search_view)
		{
			_search_view->set_query_label(res.symbol_name);
			_search_view->populate();
		}
		set_message(res.matches.empty() ? std::format("No references found for '{}'.", res.symbol_name)
		                                : std::format("{} reference{} to '{}'{}", res.matches.size(),
		                                              res.matches.size() == 1 ? "" : "s", res.symbol_name,
		                                              res.limit_reached ? " (limit reached)" : ""));
		refresh_minimap_markers();
	});
}

void app_state::go_to_test()
{
	const auto active = active_item();
	if (!active || active->is_folder || active->path.is_empty() || !root_item()) return;
	std::vector<core::file_path> all;
	collect_all_file_paths(root_item(), all);
	if (const auto target = cpp::find_test_counterpart(active->path, all))
	{
		open_location(*target);
		set_message(std::format("Switched to {}", target->name().sv()));
	}
	else
	{
		set_message(std::format("No matching test/implementation file found for {}.", active->name));
	}
}

std::pair<std::string, int> app_state::sticky_scope_at(const int top_line_0based) const
{
	if (!_cpp_index || top_line_0based <= 0) return {};
	const auto active = active_item();
	if (!active || active->is_folder || !is_indexable_source(active->path.str())) return {};
	const auto fid = _cpp_index->find_file(active->path.str());
	if (fid == 0) return {};

	const auto scopes = _cpp_index->enclosing_symbols(fid, static_cast<uint32_t>(top_line_0based));
	if (scopes.empty()) return {};

	std::string label;
	int jump_line = -1;
	const cpp::symbol* inner = nullptr;
	for (const auto& s : scopes)
	{
		if (!label.empty()) label += " \xE2\x80\xBA ";
		label += _cpp_index->name_of(s);
		jump_line = static_cast<int>(s.line);
		inner = &s;
	}
	if (jump_line >= 0) label += std::format("  (line {})", jump_line + 1);
	if (inner && inner->kind == cpp::symbol_kind::function)
	{
		if (inner->complexity > 0)
			label += std::format("  \xC2\xB7  cx {} (nest {})", inner->complexity, inner->max_nesting);
		if (_reverse_index)
		{
			const auto nm = _cpp_index->name_of(*inner);
			if (nm.size() >= 2)
			{
				const auto files = _reverse_index->files_with_ident(nm);
				if (!files.empty())
					label += std::format("  \xC2\xB7  {} {}", files.size(), files.size() == 1 ? "file" : "files");
			}
		}
	}
	return {std::move(label), jump_line};
}

void app_state::refresh_minimap_markers()
{
	if (!_doc_view) return;
	const auto active = active_item();
	if (!active || active->is_folder || active->path.is_empty())
	{
		_doc_view->set_minimap_markers({});
		return;
	}

	std::vector<ui::minimap_marker> markers;

	// 1. Lines an external reload changed (left edge, green)
	if (const auto it = _reloaded_lines.find(active->path.str()); it != _reloaded_lines.end())
	{
		for (const int line : it->second) markers.push_back({line, core::rgba(72, 185, 115), 0});
	}

	// 2. Lines changed since the checkpoint (left edge, amber), and the review's findings on them (right edge, by
	// severity)
	if (const auto* entry = review_entry(active->path))
	{
		for (const auto& [first, last] : entry->report.added_ranges)
			for (int line = first; line <= last; ++line) markers.push_back({line, core::rgba(222, 160, 70), 0});
		for (const auto& s : entry->report.signals)
		{
			if (s.line < 0) continue;
			const auto clr = s.severity == review::level::warning   ? core::rgba(235, 76, 76)
			                 : s.severity == review::level::caution ? core::rgba(230, 178, 66)
			                                                        : core::rgba(96, 150, 206);
			markers.push_back({s.line, clr, 1});
		}
	}

	// 3. Active search/reference hits in this file (full width, muted blue)
	for (const auto& sr : active->search_results)
	{
		if (sr.line_number >= 0) markers.push_back({sr.line_number, core::rgba(86, 156, 214), 2});
	}

	_doc_view->set_minimap_markers(std::move(markers));
}

void app_state::update_changed_symbols_for(const core::file_path& path, const std::span<const int> changed_lines)
{
	if (!_cpp_index || path.is_empty() || !is_indexable_source(path.str())) return;
	const auto fid = _cpp_index->find_file(path.str());
	if (fid == 0) return;

	std::vector<int> sorted(changed_lines.begin(), changed_lines.end());
	std::ranges::sort(sorted);
	sorted.erase(std::unique(sorted.begin(), sorted.end()), sorted.end());

	const auto syms = _cpp_index->changed_symbols(fid, sorted);
	if (syms.empty())
	{
		_changed_file_symbols.erase(path.str());
		return;
	}

	std::vector<changed_symbol_entry> entries;
	entries.reserve(syms.size());
	for (const auto& s : syms)
		entries.push_back({_cpp_index->qualified_name(s), std::string(cpp::to_string(s.kind)),
		                   static_cast<int>(s.line)});
	_changed_file_symbols[path.str()] = std::move(entries);
	invalidate(invalid::changes_populate);
}
