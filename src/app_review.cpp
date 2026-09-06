// app_review.cpp — The Review: what changed since the checkpoint, or HEAD before one is set, read off the UI thread
// and analysed file by file; the queue it fills, ordered so what needs eyes comes first; the checkpoint that ends a turn
// of review; the notes and findings handed back to the agent as a prompt; new dependencies checked online when the
// user asks; and the trends the history shows, week by week.
//
// git stays read-only: the baseline's texts come from one `git cat-file --batch` per repository, and the checkpoint
// keeps in memory the text of each file that differed from HEAD when it was set.

#include "pch.h"

#include "app_state.h"
#include "quick_open.h"
#include "review_audit.h"
#include "view_diff.h"
#include "view_explore.h"
#include "view_list_changes.h"

namespace
{
	constexpr int64_t review_settle_ms = 350;
	// What one review reads at most: the files, a file's size, and an untracked folder's files
	constexpr size_t max_review_files = 400;
	constexpr uint64_t max_review_bytes = 1024 * 1024;
	constexpr size_t max_untracked_listed = 300;
	// What a checkpoint keeps of the files that differ from HEAD when it is set
	constexpr uint64_t max_checkpoint_bytes = 64ull * 1024 * 1024;

	std::optional<std::string> read_disk_text(const core::file_path& path, const uint64_t max_bytes, bool& too_large)
	{
		too_large = false;
		const auto handle = platform::open_file(path, platform::file_open_mode::read);
		if (!handle) return std::nullopt;
		const auto size = handle->size();
		if (size > max_bytes)
		{
			too_large = true;
			return std::string{};
		}
		std::string out(static_cast<size_t>(size), '\0');
		const auto got = size == 0 ? 0u
		                           : handle->read(reinterpret_cast<uint8_t*>(out.data()), static_cast<uint32_t>(size));
		out.resize(got);
		return out;
	}

	core::file_path combine(const core::file_path& folder, const std::string_view rel)
	{
		core::folder_path base{folder.str()};
		const auto slash = rel.find_last_of('/');
		if (slash == std::string_view::npos) return base.combine_file(rel);
		return base.combine(rel.substr(0, slash)).combine_file(rel.substr(slash + 1));
	}

	// A path from the folder open, '/' between its parts; the path itself where it is outside
	std::string relative_to(const core::file_path& root, const core::file_path& path)
	{
		const auto& r = root.str();
		const auto& p = path.str();
		auto rel = p.size() > r.size() && workspace::contains(root, path)
		               ? p.substr(r.size() + (core::is_path_sep(r.back()) ? 0 : 1))
		               : p;
		std::ranges::replace(rel, '\\', '/');
		return rel;
	}

	// The files of an untracked folder, which git names with the folder alone: a module the agent added is a folder
	// of new files, each one to review
	void expand_untracked(const core::file_path& repo, const std::string& folder, std::map<std::string, char>& out,
	                      size_t& budget)
	{
		std::vector<std::string> pending{folder.ends_with('/') ? folder.substr(0, folder.size() - 1) : folder};
		while (!pending.empty() && budget > 0)
		{
			const auto rel = std::move(pending.back());
			pending.pop_back();
			auto contents = platform::iterate_file_items(core::folder_path{combine(repo, rel + "/x").folder()}, false);
			if (!contents.success) continue;
			for (const auto& f : contents.files)
			{
				if (budget == 0) break;
				out.emplace(rel + "/" + std::string(f.name.sv()), 'U');
				--budget;
			}
			for (const auto& f : contents.folders)
				if (!workspace::is_artifact_folder(f.name.sv()))
					pending.push_back(rel + "/" + std::string(f.name.sv()));
		}
	}

	struct review_job
	{
		core::file_path root;
		core::file_path git;
		bool since_checkpoint = false;
		int64_t checkpoint_time = 0;

		struct repo
		{
			core::file_path path;
			std::string name;
			// What the baseline is read at: the checkpoint's commit, or HEAD
			std::string rev = "HEAD";
			std::vector<git::file_status> files;
			// What commits since the checkpoint touched, and what the checkpoint kept the text of
			std::vector<std::string> committed;
			std::vector<std::string> kept;
		};
		std::vector<repo> repos;
		std::unordered_map<std::string, std::shared_ptr<const std::string>, core::ihash, core::ieq> kept_texts;
		std::function<trends::object_reader(const core::file_path&, const core::file_path&)> open_reader;
		idx::reverse_index_ptr reverse;
		// The include folders a configure named, where an include outside the folder open is found
		std::vector<core::file_path> include_dirs;
	};

	review::model run_review_job(const review_job& job)
	{
		std::vector<review::candidate> candidates;
		size_t budget = max_review_files;
		for (const auto& repo : job.repos)
		{
			// Each path once, with git's letter for it where git has one
			std::map<std::string, char> paths;
			size_t untracked_budget = max_untracked_listed;
			for (const auto& f : repo.files)
			{
				if (f.path.empty()) continue;
				if (f.path.back() == '/') expand_untracked(repo.path, f.path, paths, untracked_budget);
				else paths.emplace(f.path, f.code);
			}
			for (const auto& rel : repo.committed) paths.emplace(rel, ' ');
			for (const auto& rel : repo.kept) paths.emplace(rel, ' ');
			if (paths.empty()) continue;

			const auto reader = job.open_reader ? job.open_reader(job.git, repo.path) : trends::object_reader{};
			for (const auto& [rel, code] : paths)
			{
				if (budget == 0) break;
				--budget;
				review::candidate c;
				c.path = combine(repo.path, rel);
				c.rel_path = relative_to(job.root, c.path);
				c.repo_name = repo.name;
				c.code = code;
				if (const auto kept = job.kept_texts.find(review::path_key(c.path.str())); kept != job.kept_texts.end())
					c.baseline = *kept->second;
				else if (reader) c.baseline = reader(repo.rev, rel);
				bool too_large = false;
				c.current = read_disk_text(c.path, max_review_bytes, too_large);
				c.too_large = too_large || (c.baseline && c.baseline->size() > max_review_bytes);
				candidates.push_back(std::move(c));
			}
		}

		// What the change as a whole needs: the texts of files it did not touch, the tests that name a function, and
		// whether an include resolves
		std::unordered_map<std::string, const review::candidate*, core::ihash, core::ieq> by_rel;
		for (const auto& c : candidates) by_rel.emplace(c.rel_path, &c);
		std::unordered_map<std::string, std::optional<std::string>, core::ihash, core::ieq> read_cache;
		const auto read_rel = [&](const std::string_view rel) -> std::optional<std::string>
		{
			if (const auto it = by_rel.find(std::string(rel)); it != by_rel.end()) return it->second->current;
			const auto key = std::string(rel);
			if (const auto it = read_cache.find(key); it != read_cache.end()) return it->second;
			bool too_large = false;
			auto text = read_disk_text(combine(job.root, rel), max_review_bytes, too_large);
			if (too_large) text.reset();
			return read_cache.emplace(key, std::move(text)).first->second;
		};

		review::change_context ctx;
		ctx.read_file = read_rel;
		// A path in the folder open, or an include the compiler finds through a configure's include folders: the
		// path's tail under one of them, as "libdesktop/ui/x.h" under a sibling's include folder
		std::unordered_map<std::string, bool, core::ihash, core::ieq> exists_cache;
		const auto exists = [&](const core::file_path& path)
		{
			const auto [it, added] = exists_cache.try_emplace(path.str(), false);
			if (added) it->second = platform::exists(path);
			return it->second;
		};
		ctx.file_exists = [&](const std::string_view rel)
		{
			if (exists(combine(job.root, rel))) return true;
			for (auto tail = rel; !tail.empty();)
			{
				for (const auto& dir : job.include_dirs)
					if (exists(combine(dir, tail))) return true;
				const auto slash = tail.find('/');
				if (slash == std::string_view::npos) break;
				tail.remove_prefix(slash + 1);
			}
			return false;
		};
		if (job.reverse)
		{
			ctx.tests_referencing = [&](const std::string_view identifier)
			{
				std::vector<std::string> tests;
				for (const auto id : job.reverse->files_with_ident(identifier))
				{
					auto rel = relative_to(job.root, job.reverse->files[id]);
					if (review::is_test_path(rel)) tests.push_back(std::move(rel));
					if (tests.size() >= 20) break;
				}
				return tests;
			};
			ctx.files_containing = [&](const std::string_view needle)
			{
				std::vector<std::string> found;
				const auto ids = job.reverse->candidate_files_for_substring(needle);
				if (!ids) return found;
				size_t checked = 0;
				for (const auto id : *ids)
				{
					if (++checked > 40) break;
					auto rel = relative_to(job.root, job.reverse->files[id]);
					if (const auto text = read_rel(rel); text && text->find(needle) != std::string::npos)
						found.push_back(std::move(rel));
				}
				return found;
			};
		}

		auto m = review::analyse(candidates, ctx);
		m.since_checkpoint = job.since_checkpoint;
		m.checkpoint_time = job.checkpoint_time;
		return m;
	}
}

//
// The queue in the sidebar
//

void app_state::toggle_changes_panel()
{
	set_changes_panel(!_changes_panel || is_search(get_mode()));
}

void app_state::set_changes_panel(const bool visible)
{
	if (visible && is_search(get_mode())) set_mode(with_search(get_mode(), false));
	if (_changes_panel != visible)
	{
		remember_panel_ratio();
		_changes_panel = visible;
		apply_panel_ratio();
	}
	if (visible)
	{
		if (!_review && !_review_building) request_review();
		populate_changes_panel();
	}
	place_panes();
	if (_frame) _frame->layout();
	set_focus(view_focus::list);
	update_bars();
}

void app_state::remember_panel_ratio()
{
	if (_panel_element) (_changes_panel ? _review_splitter : _panel_splitter)._ratio = _panel_element->ratio();
}

void app_state::apply_panel_ratio()
{
	if (_panel_element) _panel_element->ratio((_changes_panel ? _review_splitter : _panel_splitter)._ratio);
}

void app_state::populate_changes_panel()
{
	if (!_changes_view) return;
	review_queue_data data;
	data.model = _review;
	data.is_reviewed = [this](const review::file_entry& f)
	{
		return is_file_reviewed(f.path);
	};
	data.notes = _notes;
	data.baseline = baseline_label();
	data.building = _review_building || _review_due_ms != 0;
	data.has_git = std::ranges::any_of(_repos, [](const repository& r) { return r.git; });
	data.multi_repo = _repos.size() > 1;
	_changes_view->populate(std::move(data));
	sync_sidebar_nav();
}

std::vector<core::file_path> app_state::all_changed_files() const
{
	// The queue's order: what needs eyes, then what to skim, then what is reviewed
	std::vector<core::file_path> result;
	if (!_review) return result;
	for (const auto g : {review::group::needs_eyes, review::group::skim, review::group::reviewed})
		for (const auto& f : _review->files)
			if (f.group_for(is_file_reviewed(f.path)) == g) result.push_back(f.path);
	return result;
}

void app_state::step_changed_file(const bool forward)
{
	const auto files = all_changed_files();
	if (files.empty())
	{
		set_message(_checkpoint ? "Nothing changed since the checkpoint." : "Nothing has changed.");
		return;
	}
	const auto current = _changes_shown && _changes_item ? _changes_item->path
	                     : active_item()                 ? active_item()->path
	                                                     : core::file_path{};
	const auto count = static_cast<int>(files.size());
	const auto at = static_cast<int>(std::ranges::find(files, current) - files.begin());
	const auto next = at >= count ? (forward ? 0 : count - 1) : (at + (forward ? 1 : count - 1)) % count;
	const auto& path = files[static_cast<size_t>(next)];
	record_location();
	if (_changes_view) _changes_view->select_path(path);
	if (const auto item = item_in_browser(path)) show_changes(item);
}

//
// Reading the review
//

void app_state::request_review()
{
	if (_review_building)
	{
		_review_again = true;
		return;
	}
	_review_due_ms = core::now_ms() + review_settle_ms;
	platform::set_frame_delay(disk_tick);
}

void app_state::rebuild_review()
{
	_review_due_ms = 0;
	if (_review_building)
	{
		_review_again = true;
		return;
	}
	const auto root = root_item();
	if (!root || root->path.is_empty()) return;
	if (find_git().is_empty() && !_checkpoint) return;

	review_job job;
	job.root = root->path;
	job.git = _git_path;
	job.open_reader = open_object_reader;
	job.reverse = _reverse_index;
	if (_checkpoint)
	{
		job.since_checkpoint = true;
		job.checkpoint_time = _checkpoint->time;
		job.kept_texts.insert(_checkpoint->texts.begin(), _checkpoint->texts.end());
	}
	for (auto& r : _repos)
	{
		if (!r.git || !r.status_known) continue;
		workspace::load_cmake(r);
		for (const auto& dir : r.cmake_project.include_dirs)
			if (std::ranges::find(job.include_dirs, dir) == job.include_dirs.end()) job.include_dirs.push_back(dir);
		review_job::repo jr;
		jr.path = r.path;
		jr.name = r.name;
		jr.files = r.status.files;
		if (_checkpoint)
		{
			const auto head = _checkpoint->heads.find(r.path.str());
			const auto checkpoint_head = head == _checkpoint->heads.end() ? std::string{} : head->second;
			if (!checkpoint_head.empty()) jr.rev = checkpoint_head;
			// What commits since the checkpoint touched, newest first until the checkpoint's own
			if (!checkpoint_head.empty() && checkpoint_head != r.status.head_oid && r.history)
			{
				for (const auto& c : r.history->commits)
				{
					if (!c.hash.empty() && checkpoint_head.starts_with(c.hash)) break;
					for (auto t = c.first_touch; t < c.first_touch + c.touch_count && t < r.history->touches.size();
					     ++t)
						jr.committed.push_back(r.history->paths[r.history->touches[t].path_id]);
				}
			}
			const auto prefix = review::path_key(r.path.str()) + "/";
			for (const auto& [key, text] : _checkpoint->texts)
				if (key.size() > prefix.size() &&
				    core::icmp(std::string_view(key).substr(0, prefix.size()), prefix) == 0)
					jr.kept.push_back(key.substr(prefix.size()));
		}
		job.repos.push_back(std::move(jr));
	}

	_review_building = true;
	const auto generation = ++_review_generation;
	if (_changes_panel) populate_changes_panel();
	in_background([job = std::move(job)] {
		return std::make_shared<review::model>(run_review_job(job));
	}, [this, generation](std::shared_ptr<review::model> model) { on_review_built(std::move(model), generation); });
}

void app_state::on_review_built(review::model_ptr model, const uint32_t generation)
{
	_review_building = false;
	// A review read before the folder changed, or the checkpoint moved, says nothing of what is there now
	if (generation != _review_generation || !model)
	{
		if (std::exchange(_review_again, false)) request_review();
		return;
	}

	auto fresh = std::make_shared<review::model>(*model);
	fresh->generation = generation;
	review::apply_verdicts(*fresh, [this](const deps::dependency& d) -> const deps::verdict*
	{
		const auto it = _dependency_verdicts.find(review::dependency_key(d));
		return it == _dependency_verdicts.end() ? nullptr : &it->second;
	}, code::today_day());
	_review = fresh;

	// The functions each change touched, which the map and the minimap mark
	_changed_file_symbols.clear();
	for (const auto& f : _review->files)
	{
		std::vector<changed_symbol_entry> entries;
		for (const auto& fn : f.report.functions)
			if (fn.new_complexity >= 0) entries.push_back({fn.name, "function", fn.line});
		if (!entries.empty()) _changed_file_symbols[f.path.str()] = std::move(entries);
	}

	check_dependencies(*_review);
	if (_changes_shown && _changes_item && !_changes_against_disk) show_findings_of(_changes_item->path);
	refresh_minimap_markers();
	annotate_document();
	invalidate(invalid::changes_populate | invalid::explore_model | invalid::sidebar_overview | invalid::doc |
	           invalid::files_populate);
	update_bars();
	if (std::exchange(_review_again, false)) request_review();
}

void app_state::clear_review_state()
{
	++_review_generation;
	_review.reset();
	_review_due_ms = 0;
	_review_again = false;
	_checkpoint.reset();
	_checkpoint_pending = false;
	_notes.clear();
	_reviewed_files.clear();
	_changed_file_symbols.clear();
	_trends.clear();
	_trends_history.clear();
	_trends_total.reset();
}

const core::file_path& app_state::find_git()
{
	if (!_git_searched)
	{
		_git_searched = true;
		_git_path = platform::find_executable("git");
	}
	return _git_path;
}

std::string app_state::baseline_label() const
{
	if (!_checkpoint) return "HEAD";
	std::tm local{};
	if (!core::local_time(static_cast<std::time_t>(_checkpoint->time), local)) return "the checkpoint";
	std::tm now{};
	const auto today = core::local_time(std::time(nullptr), now) && now.tm_yday == local.tm_yday &&
	                   now.tm_year == local.tm_year;
	static constexpr std::array<std::string_view, 7> days{"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
	return today ? std::format("the checkpoint at {:02}:{:02}", local.tm_hour, local.tm_min)
	             : std::format("the checkpoint on {} {:02}:{:02}", days[static_cast<size_t>(local.tm_wday % 7)],
	                           local.tm_hour, local.tm_min);
}

//
// The checkpoint
//

void app_state::set_checkpoint()
{
	if (_checkpoint_pending) return;
	const auto any_git = std::ranges::any_of(_repos, [](const repository& r) { return r.git && r.status_known; });
	if (!any_git)
	{
		set_message("A checkpoint needs a git repository whose status has been read.");
		return;
	}

	// Each repository's HEAD, and the text of every file that differs from it, as they are now
	checkpoint_state state;
	state.time = static_cast<int64_t>(std::time(nullptr));
	std::vector<core::file_path> dirty;
	for (const auto& r : _repos)
	{
		if (!r.git || !r.status_known) continue;
		state.heads[r.path.str()] = r.status.head_oid;
		std::map<std::string, char> paths;
		size_t budget = max_untracked_listed;
		for (const auto& f : r.status.files)
		{
			if (f.path.empty()) continue;
			if (f.path.back() == '/') expand_untracked(r.path, f.path, paths, budget);
			else paths.emplace(f.path, f.code);
		}
		for (const auto& [rel, code] : paths) dirty.push_back(combine(r.path, rel));
	}

	_checkpoint_pending = true;
	set_message("Setting the checkpoint...");
	in_background(
		[state = std::move(state), dirty = std::move(dirty)]() mutable
	{
		uint64_t total = 0;
		for (const auto& path : dirty)
		{
			bool too_large = false;
			auto text = read_disk_text(path, max_review_bytes, too_large);
			if (!text || too_large || total + text->size() > max_checkpoint_bytes) continue;
			total += text->size();
			state.texts.emplace(review::path_key(path.str()), std::make_shared<const std::string>(std::move(*text)));
		}
		return std::make_shared<checkpoint_state>(std::move(state));
	}, [this](std::shared_ptr<checkpoint_state> state)
	{
		_checkpoint_pending = false;
		_checkpoint = std::move(*state);
		// Everything before the checkpoint has been seen; the queue starts again from here
		++_review_generation;
		auto empty = std::make_shared<review::model>();
		empty->since_checkpoint = true;
		empty->checkpoint_time = _checkpoint->time;
		_review = std::move(empty);
		_reviewed_files.clear();
		_changed_file_symbols.clear();
		set_message(std::format("Checkpoint set: the Review now shows what changes after {}.",
		                        baseline_label().substr(std::string_view("the checkpoint ").size())));
		if (_changes_shown && !_changes_against_disk) refresh_changes();
		request_review();
		refresh_minimap_markers();
		invalidate(invalid::changes_populate | invalid::explore_model | invalid::sidebar_overview | invalid::doc |
		           invalid::files_populate);
		update_bars();
	});
}

void app_state::clear_checkpoint()
{
	if (!_checkpoint) return;
	_checkpoint.reset();
	++_review_generation;
	_review.reset();
	set_message("Checkpoint cleared: the Review shows the changes against HEAD again.");
	if (_changes_shown && !_changes_against_disk) refresh_changes();
	request_review();
	invalidate(invalid::changes_populate | invalid::explore_model | invalid::sidebar_overview | invalid::doc);
	update_bars();
}

//
// What the review found
//

const review::file_entry* app_state::review_entry(const core::file_path& path) const
{
	return _review && !path.is_empty() ? _review->find(path) : nullptr;
}

bool app_state::is_review_changed_line(const core::file_path& path, const int line_0based) const
{
	const auto* entry = review_entry(path);
	if (!entry) return false;
	const auto& ranges = entry->report.added_ranges;
	const auto it = std::ranges::upper_bound(ranges, line_0based, {}, &std::pair<int, int>::first);
	return it != ranges.begin() && line_0based <= std::prev(it)->second;
}

bool app_state::has_findings() const
{
	if (!_review) return false;
	return std::ranges::any_of(_review->files, [this](const review::file_entry& f)
	{ return f.has_findings() && !is_file_reviewed(f.path); });
}

const review::file_entry* app_state::review_target() const
{
	if (_changes_shown && _changes_item && !_changes_against_disk)
		if (const auto* entry = review_entry(_changes_item->path)) return entry;
	if (_changes_panel && _changes_view)
		if (const auto* entry = review_entry(_changes_view->selected_path())) return entry;
	const auto item = active_item();
	return item && !item->is_folder ? review_entry(item->path) : nullptr;
}

void app_state::mark_reviewed_and_next()
{
	const auto* entry = review_target();
	if (!entry) return;
	const auto path = entry->path;
	if (!is_file_reviewed(path)) toggle_file_reviewed(path);
	review_next_after(path);
}

void app_state::review_next_after(const core::file_path& path)
{
	// The next file still to review, in the queue's order after this one
	const auto files = all_changed_files();
	const auto at = std::ranges::find(files, path);
	const auto after = at == files.end() ? files.begin() : std::next(at);
	auto next = std::find_if(after, files.end(), [this](const core::file_path& p) { return !is_file_reviewed(p); });
	if (next == files.end())
		next = std::find_if(files.begin(), files.end(),
		                    [this](const core::file_path& p) { return !is_file_reviewed(p); });
	if (next == files.end())
	{
		set_message(std::format("{} reviewed: that is everything. Set a checkpoint to start the next turn from here.",
		                        path.name().sv()));
		if (_changes_shown) close_changes();
		return;
	}
	record_location();
	if (_changes_view) _changes_view->select_path(*next);
	if (const auto item = item_in_browser(*next)) show_changes(item);
}

void app_state::show_findings_of(const core::file_path& path)
{
	if (!_diff_view) return;
	std::vector<diff_view::finding_chip> chips;
	if (const auto* entry = review_entry(path))
	{
		for (const auto& s : entry->report.signals)
		{
			auto text = s.message;
			if (s.line >= 0) text = std::format(":{} {}", s.line + 1, text);
			chips.push_back({std::move(text), s.line, static_cast<uint8_t>(s.severity), review::message_line(s)});
		}
	}
	_diff_view->set_findings(std::move(chips));
}

void app_state::step_finding(const bool forward)
{
	// Every finding above info in what is left to review, in the queue's order
	std::vector<std::pair<core::file_path, int>> findings;
	for (const auto& path : all_changed_files())
	{
		const auto* entry = review_entry(path);
		if (!entry || is_file_reviewed(path)) continue;
		for (const auto& s : entry->report.signals)
			if (s.severity != review::level::info) findings.emplace_back(path, s.line);
	}
	if (findings.empty())
	{
		set_message("The review found nothing left to look at.");
		return;
	}

	// From the finding shown, or the place the changes or the editor show
	const auto active = active_item();
	const auto shown = _changes_shown && _changes_item ? _changes_item->path
	                   : active && !active->is_folder  ? active->path
	                                                   : core::file_path{};
	const auto count = static_cast<int>(findings.size());
	int at = -1;
	for (int i = 0; i < count; ++i)
		if (findings[static_cast<size_t>(i)] == std::pair{shown, _last_finding_line}) at = i;
	const auto next = at < 0 ? (forward ? 0 : count - 1) : (at + (forward ? 1 : count - 1)) % count;
	const auto& [path, line] = findings[static_cast<size_t>(next)];
	_last_finding_line = line;
	// The changes stay the changes; anywhere else a finding opens in the editor, its message over its line
	std::string said;
	if (const auto* entry = review_entry(path))
		for (const auto& s : entry->report.signals)
			if (s.line == line && s.severity != review::level::info)
			{
				said = std::format("{} of {}: {}", next + 1, count, s.message);
				break;
			}
	if (_changes_shown && !_changes_against_disk)
	{
		record_location();
		if (_changes_view) _changes_view->select_finding(path, line);
		if (const auto item = item_in_browser(path))
		{
			show_changes(item);
			if (_diff_view) _diff_view->reveal_line(path, line);
		}
		if (!said.empty()) set_message(said);
	}
	else open_finding(path, line, std::move(said));
}

void app_state::open_finding(const core::file_path& path, const int line, std::string message)
{
	const auto item = item_in_browser(path);
	if (!item) return;
	record_location();
	_chosen_finding = {path, line};
	_last_finding_line = line;
	if (_changes_view) _changes_view->select_finding(path, line);
	set_focus(view_focus::text);
	open_path_and_select(item, std::max(0, line), 0, 0, std::move(message));
}

void app_state::choose_finding(const core::file_path& path, const int line)
{
	_chosen_finding = {path, line};
	_last_finding_line = line;
	annotate_document();
}

void app_state::clear_chosen_finding()
{
	if (_chosen_finding.path.is_empty()) return;
	_chosen_finding = {};
	annotate_document();
}

void app_state::annotate_document()
{
	if (!_doc_view) return;
	const auto item = active_item();
	if (item && !item->is_folder && !_chosen_finding.path.is_empty() && item->path == _chosen_finding.path)
		_doc_view->set_annotations(finding_annotations(_chosen_finding.path, _chosen_finding.line));
	else _doc_view->set_annotations({});
}

std::vector<ui::line_annotation> app_state::finding_annotations(const core::file_path& path, const int line) const
{
	std::vector<ui::line_annotation> notes;
	const auto* entry = review_entry(path);
	if (!entry) return notes;
	const auto& colors = palette::current();
	for (const auto& s : entry->report.signals)
	{
		if (s.line != line) continue;
		const auto level = static_cast<int>(s.severity);
		notes.push_back({.line = std::max(0, s.line),
		                 .text = review::message_line(s),
		                 .background = palette::finding_background(colors, level),
		                 .text_color = palette::finding_text(colors, level),
		                 .accent = palette::finding(level)});
		// A line with more than this to say shows the most important, as the signals are ordered
		if (notes.size() == 3) break;
	}
	return notes;
}

//
// Notes for the agent
//

void app_state::add_note(const core::file_path& on, int line)
{
	auto path = on;
	if (path.is_empty())
	{
		if (_changes_shown && _changes_item && _diff_view)
		{
			path = _changes_item->path;
			line = _diff_view->line_in_view();
		}
		else if (const auto item = active_item(); item && !item->is_folder && item->doc)
		{
			path = item->path;
			line = item->doc->cursor_pos().y;
		}
	}
	if (path.is_empty() || !path.is_save_valid())
	{
		set_message("A note goes on a line of a saved file.");
		return;
	}

	// The line's text, quoted in the prompt so the agent finds the place however the lines have moved
	std::string context;
	if (const auto item = find_item_recursively(root_item(), path);
	    item && item->doc && line >= 0 && line < static_cast<int>(item->doc->size()))
		(*item->doc)[line].render(context);
	const auto rel = root_item() ? relative_to(root_item()->path, path) : path.str();
	const auto where = line >= 0 ? std::format("{}:{}", path.name().sv(), line + 1) : std::string(path.name().sv());
	open_address(quick_open::text_entry(*this, std::format("A note on {} for the agent", where),
	                                    std::format("Add the note on {}", where),
	                                    [path, rel, line, context](app_state& app, const std::string& text)
	{
		app._notes.push_back({path, rel, line, text, context});
		app.set_message(
			std::format("Noted. {} notes so far; Copy as Prompt gathers them for the agent.", app._notes.size()));
		app.invalidate(invalid::changes_populate);
		app.update_bars();
	}),
	             "");
}

void app_state::remove_note(const size_t index)
{
	if (index >= _notes.size()) return;
	_notes.erase(_notes.begin() + static_cast<std::ptrdiff_t>(index));
	set_message("Note removed.");
	invalidate(invalid::changes_populate);
}

void app_state::copy_prompt()
{
	if (!_review && _notes.empty()) return;
	const review::model empty;
	const auto& m = _review ? *_review : empty;
	const auto text = review::make_prompt(_notes, m, baseline_label(),
	                                      [this](const review::file_entry& f) { return is_file_reviewed(f.path); });
	if (!platform::set_clipboard(text)) return;
	int findings = 0;
	for (const auto& f : m.files)
		if (!is_file_reviewed(f.path)) findings += f.warnings + f.cautions;
	set_message(std::format("Copied a prompt with {} notes and {} findings for the agent.", _notes.size(), findings));
}

//
// New dependencies, checked online when the user asks
//

void app_state::set_check_dependencies_online(const bool enabled)
{
	_check_dependencies_online = enabled;
	set_message(enabled ? "New dependencies will be checked with their registries: crates.io, npm, PyPI and NuGet."
	                    : "New dependencies are no longer checked online.");
	if (enabled && _review) check_dependencies(*_review);
}

void app_state::check_dependencies(const review::model& model)
{
	if (!_check_dependencies_online) return;
	for (const auto& f : model.files)
	{
		for (const auto& d : f.new_dependencies)
		{
			if (!deps::can_check_online(d.eco)) continue;
			const auto key = review::dependency_key(d);
			if (_dependency_verdicts.contains(key) || _dependency_checks_running.contains(key)) continue;
			_dependency_checks_running.insert(key);
			in_background([check = check_dependency_online, eco = d.eco, name = d.name] { return check(eco, name); },
			              [this, key](deps::verdict v)
			{
				_dependency_checks_running.erase(key);
				_dependency_verdicts[key] = std::move(v);
				apply_dependency_verdicts();
			});
		}
	}
}

void app_state::apply_dependency_verdicts()
{
	if (!_review) return;
	auto updated = std::make_shared<review::model>(*_review);
	review::apply_verdicts(*updated, [this](const deps::dependency& d) -> const deps::verdict*
	{
		const auto it = _dependency_verdicts.find(review::dependency_key(d));
		return it == _dependency_verdicts.end() ? nullptr : &it->second;
	}, code::today_day());
	_review = updated;
	if (_changes_shown && _changes_item && !_changes_against_disk) show_findings_of(_changes_item->path);
	invalidate(invalid::changes_populate | invalid::sidebar_overview | invalid::doc);
	update_bars();
}

//
// Trends: what each week's commits did to the code
//

void app_state::refresh_trends()
{
	if (_trends_building || find_git().is_empty()) return;

	// The repositories whose history is read and whose trends are not, or were read from an older history
	struct pending
	{
		std::string key;
		std::shared_ptr<const git::repo_history> history;
	};
	std::vector<pending> stale;
	for (const auto& r : _repos)
	{
		if (!r.history) continue;
		const auto known = _trends_history.find(r.path.str());
		if (known != _trends_history.end() && known->second.lock() == r.history && _trends.contains(r.path.str()))
			continue;
		stale.push_back({r.path.str(), r.history});
	}
	if (stale.empty())
	{
		if (_explore_view) _explore_view->set_trends(_trends_total, false);
		return;
	}

	_trends_building = true;
	if (_explore_view) _explore_view->set_trends(_trends_total, true);
	in_background(
		[stale, git = _git_path, open = open_object_reader]
	{
		std::vector<std::pair<pending, std::shared_ptr<const trends::model>>> built;
		for (const auto& p : stale)
		{
			const auto reader = open ? open(git, p.history->repo_path) : trends::object_reader{};
			trends::model m;
			if (reader) m = trends::build(*p.history, reader);
			else m.error = "git did not start";
			built.emplace_back(p, std::make_shared<const trends::model>(std::move(m)));
		}
		return built;
	}, [this](std::vector<std::pair<pending, std::shared_ptr<const trends::model>>> built)
	{
		_trends_building = false;
		for (auto& [p, m] : built)
		{
			_trends[p.key] = m;
			_trends_history[p.key] = p.history;
		}
		std::vector<trends::model> all;
		for (const auto& [key, m] : _trends)
			if (m) all.push_back(*m);
		_trends_total = std::make_shared<const trends::model>(trends::merge(all));
		if (_explore_view) _explore_view->set_trends(_trends_total, false);
	});
}

//
// /audit: the review run over each repository's recent commits
//

namespace
{
	// git's whole output, for a console mode with no message loop to deliver it a line at a time
	std::string run_git_capture(const core::file_path& git, std::vector<std::string> args)
	{
		platform::process_options options;
		options.exe = git.str();
		options.args = std::move(args);
		const auto process = platform::process_spawn(options);
		if (!process) return {};
		platform::process_close_input(process);
		std::string out;
		char buffer[16384];
		while (const auto n = platform::process_read(process, buffer, sizeof(buffer))) out.append(buffer, n);
		return out;
	}

	// The commits with no parent: a repository's first, and any history grafted on whole
	std::vector<std::string> root_commits(const core::file_path& git, const core::file_path& repo)
	{
		std::vector<std::string> roots;
		const auto out = run_git_capture(git, {"-C", repo.str(), "rev-list", "--max-parents=0", "HEAD"});
		std::string_view rest = out;
		while (!rest.empty())
		{
			const auto end = rest.find('\n');
			const auto hash = core::trim(rest.substr(0, end));
			if (!hash.empty()) roots.emplace_back(hash);
			rest = end == std::string_view::npos ? std::string_view{} : rest.substr(end + 1);
		}
		return roots;
	}

	// The folder's test files as they are now, by the identifiers in them: where a test a commit took out of one file
	// went, read once on the first question
	class workspace_tests
	{
	public:
		workspace_tests(const core::file_path& git, const std::vector<repository>& repos) : _git(git), _repos(repos) {}

		std::vector<std::string> naming(const std::string_view identifier)
		{
			if (!_loaded) load();
			std::vector<std::string> out;
			if (const auto it = _files_of.find(std::string(identifier)); it != _files_of.end())
				for (const auto id : it->second)
				{
					out.push_back(_paths[id]);
					if (out.size() >= 20) break;
				}
			return out;
		}

	private:
		// Enough of a large folder's tests to find where tests went, without reading a monorepo's every one
		static constexpr size_t max_files_per_repository = 4000;
		static constexpr uint64_t max_bytes = 256ull * 1024 * 1024;

		void load()
		{
			_loaded = true;
			uint64_t bytes = 0;
			for (const auto& r : _repos)
			{
				const auto listed = run_git_capture(_git, {"-C", r.path.str(), "ls-files"});
				std::string_view rest = listed;
				size_t files = 0;
				while (!rest.empty() && files < max_files_per_repository && bytes < max_bytes)
				{
					const auto end = rest.find('\n');
					const auto rel = core::trim(rest.substr(0, end));
					rest = end == std::string_view::npos ? std::string_view{} : rest.substr(end + 1);
					if (!review::is_test_path(rel) || code::language_of(rel) == code::source_lang::none) continue;
					bool too_large = false;
					if (const auto text = read_disk_text(combine(r.path, rel), 2 * 1024 * 1024, too_large))
					{
						add(std::format("{}/{}", r.name, rel), *text);
						bytes += text->size();
						++files;
					}
				}
			}
		}

		// Identifiers long enough to name a test; a short one names too much to say where anything went
		void add(std::string path, const std::string_view text)
		{
			const auto id = static_cast<uint32_t>(_paths.size());
			_paths.push_back(std::move(path));
			const auto ident = [](const char c)
			{
				return std::isalnum(static_cast<unsigned char>(c)) || c == '_';
			};
			for (size_t k = 0; k < text.size();)
			{
				if (!ident(text[k]))
				{
					++k;
					continue;
				}
				auto e = k;
				while (e < text.size() && ident(text[e])) ++e;
				if (e - k >= 6)
				{
					auto& files = _files_of[std::string(text.substr(k, e - k))];
					if (files.empty() || files.back() != id) files.push_back(id);
				}
				k = e;
			}
		}

		core::file_path _git;
		const std::vector<repository>& _repos;
		bool _loaded = false;
		std::vector<std::string> _paths;
		std::unordered_map<std::string, std::vector<uint32_t>> _files_of;
	};
}

int app_state::print_review_audit(const std::string_view folder, const size_t commits, const std::string_view since,
                                  const bool json)
{
	const auto started = core::now_ms();
	const auto root = folder.empty() ? core::file_path{std::string(platform::current_directory().text().sv())}
	                                 : core::file_path{std::string(folder)};
	const auto git = platform::find_executable("git");
	if (git.is_empty())
	{
		platform::write_stdout("git was not found on PATH.\n");
		return 1;
	}

	auto repos = workspace::find_repositories(root);
	std::erase_if(repos, [](const repository& r) { return !r.git; });
	workspace_tests tests(git, repos);
	std::vector<review::commit_review> reviews;
	review::audit_limits lim;
	lim.max_commits = commits;
	for (const auto& r : repos)
	{
		const auto history = git::parse_history(run_git_capture(git, git::log_arguments(r.path,
		                                                                                static_cast<uint32_t>(commits),
		                                                                                since)),
		                                        r.path, r.name);
		std::shared_ptr<trends::batch_process> process = trends::batch_process::start(git, r.path);
		if (!process) continue;
		const trends::object_reader read = [process](const std::string_view rev, const std::string_view path)
		{
			return process->read(rev, path);
		};

		review::audit_context actx;
		actx.roots = root_commits(git, r.path);
		actx.tests_referencing = [&](const std::string_view identifier)
		{
			return tests.naming(identifier);
		};
		auto found = review::review_commits(history, read, lim, actx);
		std::ranges::move(found, std::back_inserter(reviews));
	}

	const auto seconds = static_cast<double>(core::now_ms() - started) / 1000.0;
	platform::write_stdout(json ? review::audit_json_lines(reviews)
	                            : review::audit_markdown(reviews, root.str(), repos.size(), seconds));
	return 0;
}
