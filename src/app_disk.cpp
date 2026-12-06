// app_disk.cpp — Following the disk. The folder watcher reports which folders changed; Rethinkify gathers them until a burst
// of changes settles, then compares each open document with its file - one unedited is read again where it was, one
// edited keeps its edits and says its file changed, one whose file went is kept or let go - asks git again where a
// repository changed, and lists the changed folders again, off the UI thread, putting what came and went in the tree
// and building the code index again for a source changed outside Rethinkify

#include "pch.h"

#include "app_state.h"
#include "diff.h"

namespace
{
	// A folder as the index names it: a drive's root as it is, any other without a separator at its end
	core::file_path item_path(const core::folder_path& folder)
	{
		return folder.is_root() ? core::file_path{folder} : core::file_path{folder.parent(), folder.name()};
	}

	std::string relative_path(const core::file_path& root, const core::file_path& folder)
	{
		if (folder == root) return {};
		auto relative = folder.str().substr(std::min(folder.str().size(), root.str().size() + 1));
		std::ranges::replace(relative, '\\', '/');
		return relative;
	}

	// Whether an item, or anything below it, has a document open, or a C/C++ source the index reads
	bool holds_document(const index_item_ptr& item)
	{
		return item->doc || std::ranges::any_of(item->children, holds_document);
	}

	bool holds_source(const index_item_ptr& item)
	{
		return (!item->is_folder && app_state::is_indexable_source(item->path.str())) ||
		       std::ranges::any_of(item->children, holds_source);
	}
}

void app_state::watch_root()
{
	const auto root = root_item() ? root_item()->path : core::file_path{};
	if (!watch_folders || root == _watched_root) return;
	_watched_root = root;
	_changed_folders.clear();
	_changed_repos.clear();

	std::vector<platform::watched_folder> folders;
	if (!root.is_empty() && platform::is_directory(root)) folders.push_back({core::folder_path{root.str()}, true});
	watch_folders(folders);
}

bool app_state::knows_folder(const core::file_path& folder)
{
	if (_known_folders_generation != _tree_generation)
	{
		_known_folders.clear();
		const auto add = [this](const auto& self, const index_item_ptr& item) -> void
		{
			// A folder not yet listed shows nothing that could change
			if (!item || !item->is_folder || item->lazy || item->is_deleted) return;
			_known_folders.insert(item->path);
			for (const auto& child : item->children) self(self, child);
		};
		if (root_item()) add(add, root_item());
		_known_folders_generation = _tree_generation;
	}
	return _known_folders.contains(folder);
}

void app_state::folder_changed(const core::folder_path folder)
{
	const auto root = root_item();
	if (!root || root->path.is_empty()) return;
	const auto path = item_path(folder);

	// Inside a repository's .git: what git says of it, after a commit, a checkout or a stash made elsewhere
	const auto repo = std::ranges::find_if(_repos, [&](const repository& r)
	{ return r.git && workspace::contains(core::folder_path{r.path.str()}.combine_file(".git"), path); });
	if (repo != _repos.end()) _changed_repos.insert(repo->path);
	// A folder the tree leaves out - a build's output, scratch space not yet opened - shows nothing that changed
	else if (knows_folder(path)) _changed_folders.insert(path);
	else return;

	// Acted on once the burst it is part of has settled
	_disk_change_ms = core::now_ms();
	if (_search_due_ms == 0) platform::set_frame_delay(disk_tick);
}

void app_state::apply_disk_changes()
{
	// One listing at a time, so what an earlier one found is never put in place over what a later one did: what changed
	// meanwhile waits for it, the frame ticking on
	if (_disk_listing) return;
	const auto folders = std::exchange(_changed_folders, {});
	auto repos = std::exchange(_changed_repos, {});
	_disk_change_ms = 0;
	const auto root = root_item();
	if (!root || root->path.is_empty()) return;

	check_open_documents();

	// What git says of each repository a change was in, which brings the review up to date
	for (const auto& folder : folders)
		if (const auto i = workspace::repository_of(_repos, folder); i >= 0 && _repos[static_cast<size_t>(i)].git)
			repos.insert(_repos[static_cast<size_t>(i)].path);
	for (const auto& repo : repos) refresh_git(repo);

	// Each changed folder's names as the tree has them: those the disk holds, so not a document never saved, one kept
	// after its file went, or a file from outside the folder shown at the top
	const auto workspace = !_repos.empty() && !(_repos.front().path == root->path);
	std::vector<disk_listing> listings;
	for (const auto& folder : folders)
	{
		const auto item = folder == root->path ? root : find_item_recursively(root, folder);
		if (!item || !item->is_folder || item->lazy || item->is_deleted) continue;
		disk_listing listing{.path = folder, .relative = relative_path(root->path, folder)};
		listing.opened_lazily = workspace && !(folder == root->path) && workspace::repository_of(_repos, folder) < 0;
		for (const auto& child : item->children)
		{
			if (child->is_deleted || child->missing_on_disk) continue;
			if (child->doc && child->doc->disk_modified_time() == 0) continue;
			if (!(item_path(child->path.folder()) == folder)) continue;
			listing.shown.push_back(child->name);
		}
		std::ranges::sort(listing.shown);
		listings.push_back(std::move(listing));
	}
	if (listings.empty()) return;

	// Listed again off the UI thread under the .gitignore rules that apply there, as the index was: a new folder's tree
	// is listed with it, and a C/C++ source whose time moved is one the index read before it changed
	auto list = [root_path = root->path, listings = std::move(listings), times = _source_times,
	             indexed_at = _indexed_at]() mutable
	{
		disk_findings found;
		for (auto& listing : listings)
		{
			const core::folder_path folder{listing.path.str()};
			const auto contents = platform::iterate_file_items(folder, false);
			// One gone is said by the folder holding it, which changed too
			if (!contents.success) continue;
			listing.listed = true;

			if (!listing.opened_lazily && platform::file_attributes(folder.combine_file(".gitignore")).modified > indexed_at)
				found.rules_changed = true;
			auto rules = listing.opened_lazily ? gitignore_rules{} : ignore_rules_for(root_path, listing.relative);
			const auto relative = [&](const std::string_view name)
			{
				return listing.relative.empty() ? std::string(name) : std::format("{}/{}", listing.relative, name);
			};
			const auto shown = [&](const std::string& name)
			{
				return std::ranges::binary_search(listing.shown, name);
			};

			std::vector<std::string> names;
			for (const auto& f : contents.folders)
			{
				auto name = std::string(f.name.sv());
				if (core::icmp(name, ".git") == 0 || (!listing.opened_lazily && rules.is_ignored(relative(name), true)))
					continue;
				if (!shown(name))
				{
					auto item = std::make_shared<index_item>(core::folder_path{listing.path.str()}.combine_file(name),
					                                         name, true);
					if (listing.opened_lazily) item->lazy = true;
					else
					{
						auto below = rules;
						load_folders(item, relative(name), below, false, {});
						found.sources_moved |= holds_source(item);
					}
					listing.added.push_back(std::move(item));
				}
				names.push_back(std::move(name));
			}
			for (const auto& f : contents.files)
			{
				auto name = std::string(f.name.sv());
				if (!listing.opened_lazily && rules.is_ignored(relative(name), false)) continue;
				const auto path = core::file_path{f.folder, f.name};
				if (!shown(name))
				{
					auto item = std::make_shared<index_item>(path, name, false);
					item->file_size = f.attributes.size;
					item->modified_time = f.attributes.modified;
					listing.added.push_back(std::move(item));
					found.sources_moved |= is_indexable_source(name);
				}
				else if (times && is_indexable_source(name))
				{
					if (const auto read = times->find(path);
					    read != times->end() && read->second != f.attributes.modified)
						found.changed_sources.emplace_back(path, f.attributes.modified);
				}
				names.push_back(std::move(name));
			}
			std::ranges::sort(names);
			std::ranges::set_difference(listing.shown, names, std::back_inserter(listing.removed));
		}
		return std::pair{std::move(listings), std::move(found)};
	};
	_disk_listing = true;
	in_background(std::move(list),
	              [this, root_path = root->path](const std::pair<std::vector<disk_listing>, disk_findings>& listed)
	{
		_disk_listing = false;
		// Another folder opened since: what this one did is moot
		if (!root_item() || !(root_item()->path == root_path)) return;
		apply_listings(listed.first, listed.second);
	});
}

void app_state::apply_listings(const std::vector<disk_listing>& listings, const disk_findings& found)
{
	const auto root = root_item();
	// A .gitignore changed applies below its folder, which only reading the whole tree again lists anew
	auto read_again = found.rules_changed;
	auto reshaped = false;
	auto sources = found.sources_moved;
	// A folder come or gone at the top of a folder that is no one repository may be a repository
	const auto repositories_fixed = _repos.size() == 1 && _repos.front().path == root->path;

	for (const auto& listing : listings)
	{
		if (read_again) break;
		if (!listing.listed || (listing.added.empty() && listing.removed.empty())) continue;
		const auto folder = listing.path == root->path ? root : find_item_recursively(root, listing.path);
		if (!folder || !folder->is_folder || folder->lazy) continue;

		const auto at_top = folder == root && !repositories_fixed;
		const auto is_folder = [](const index_item_ptr& item)
		{
			return item->is_folder;
		};
		if (at_top && std::ranges::any_of(listing.added, is_folder))
		{
			read_again = true;
			break;
		}

		const auto child_named = [&](const std::string_view name)
		{
			return std::ranges::find_if(folder->children, [&](const index_item_ptr& child)
			{ return child->name == name && item_path(child->path.folder()) == listing.path; });
		};
		for (const auto& name : listing.removed)
		{
			const auto removed = child_named(name);
			if (removed == folder->children.end()) continue;
			// A document open in what went - a name changed only in case, a folder taken away under an open file -
			// is past patching: reading the tree again keeps each where it can
			if (holds_document(*removed) || (at_top && (*removed)->is_folder))
			{
				read_again = true;
				break;
			}
			sources |= holds_source(*removed);
			folder->children.erase(removed);
			reshaped = true;
		}
		if (read_again) break;

		for (const auto& item : listing.added)
		{
			// A document kept after its file went has its name back, and is the file again
			if (std::ranges::any_of(folder->children,
			                        [&](const index_item_ptr& child) { return child->path == item->path; }))
				continue;
			folder->children.push_back(item);
			reshaped = true;
		}
		sort_children(folder);
	}

	if (read_again)
	{
		refresh_index(root->path, [this] { invalidate(invalid::files_populate); });
		return;
	}
	if (reshaped)
	{
		// A manifest come or gone is a project found or lost
		invalidate(invalid::files_populate | invalid::sidebar_overview | invalid::explore_model | invalid::projects |
		           invalid::review_model);
		// The search shown has no results in what came, and some in what went
		if (!_pending_search_text.empty()) run_pending_search();
	}

	// A source file the index read before it changed outside Rethinkify has the index built again; one Rethinkify saved is the
	// document open, which the index reads as it is wanted
	std::shared_ptr<source_times> saved;
	for (const auto& [path, time] : found.changed_sources)
	{
		if (sources) break;
		const auto item = find_item_recursively(root, path);
		if (!item || !item->doc || item->doc->disk_modified_time() != time)
		{
			sources = true;
			break;
		}
		if (!saved) saved = std::make_shared<source_times>(_source_times ? *_source_times : source_times{});
		(*saved)[path] = time;
	}
	if (sources) rebuild_cpp_index();
	else if (saved) _source_times = std::move(saved);
}

void app_state::check_open_documents()
{
	if (!root_item()) return;

	// Only a document read from its file has a time to compare: one never saved, or not yet read, has none
	std::vector<index_item_ptr> open;
	const auto collect = [&](const auto& self, const index_item_ptr& item) -> void
	{
		if (!item || item->is_deleted) return;
		if (!item->is_folder && item->doc && item->doc->disk_modified_time() > 1 && item->path.is_save_valid())
			open.push_back(item);
		for (const auto& child : item->children) self(self, child);
	};
	collect(collect, root_item());

	const auto active = active_item();
	auto marked = false;
	for (const auto& item : open)
	{
		const auto& d = item->doc;
		const auto attributes = platform::file_attributes(item->path);
		if (attributes.confirmed_missing())
		{
			if (item->missing_on_disk) continue;
			// Nothing of it would be lost: it goes, as its file has
			if (!d->is_modified() && item != active)
			{
				item->doc.reset();
				continue;
			}
			item->missing_on_disk = true;
			marked = true;
			if (item == active) describe_disk_conflict(*item);
			continue;
		}
		// A file that cannot be read now - on a share that went offline - is left as it was
		if (!attributes.exists()) continue;
		if (std::exchange(item->missing_on_disk, false)) marked = true;
		if (attributes.modified == d->disk_modified_time())
		{
			item->disk_conflict = 0;
			continue;
		}
		if (!d->is_modified())
		{
			reload_document(item);
			continue;
		}
		// Edits are never thrown away for what is on disk: they are kept, and the change is said once
		if (item->disk_conflict == attributes.modified) continue;
		item->disk_conflict = attributes.modified;
		marked = true;
		if (item == active) describe_disk_conflict(*item);
	}
	if (marked) invalidate(invalid::app_title | invalid::files_populate);
}

void app_state::reload_document(const index_item_ptr& item, const bool discard)
{
	if (!item || !item->doc || (!discard && item->doc->is_modified())) return;
	const auto generation = ++item->load_generation;
	const auto path = item->path;
	auto previous = !discard ? snapshot_document_lines(*item->doc) : std::vector<std::string>{};

	struct reload_result
	{
		loaded_file_data data;
		std::set<int> changed_lines;
		int added = 0;
		int removed = 0;
	};

	in_background(
		[path, previous = std::move(previous), discard]() mutable
	{
		reload_result res;
		res.data = load_lines(path);
		if (!discard && res.data.disk_modified_time != 0 && !previous.empty())
		{
			std::vector<std::string> next;
			next.reserve(res.data.lines.size());
			for (const auto& l : res.data.lines) next.emplace_back(l.view());
			const auto rows = diff::side_by_side(previous, next);
			for (const auto& r : rows)
			{
				if (r.kind == diff::row_kind::added || r.kind == diff::row_kind::changed)
				{
					if (r.right >= 0) res.changed_lines.insert(r.right);
					++res.added;
				}
				if (r.kind == diff::row_kind::removed || r.kind == diff::row_kind::changed) ++res.removed;
			}
		}
		return res;
	}, [this, item, path, generation, discard](reload_result res)
	{
		// A newer read, or an edit since, wins; a file gone meanwhile is the next check's to say
		if (item->load_generation != generation || !item->doc || (!discard && item->doc->is_modified())) return;
		if (res.data.disk_modified_time == 0) return;
		const auto place = place_of(item);
		item->doc->apply_loaded_data(path, std::move(res.data));
		item->disk_conflict = 0;
		item->missing_on_disk = false;
		if (res.changed_lines.empty()) _reloaded_lines.erase(path.str());
		else
		{
			std::vector<int> cl(res.changed_lines.begin(), res.changed_lines.end());
			_reloaded_lines[path.str()] = std::move(res.changed_lines);
			update_changed_symbols_for(path, cl);
		}
		if (projects::is_manifest_name(path.name().sv())) invalidate(invalid::projects);
		invalidate(invalid::review_model);
		item->file_size = platform::file_attributes(path).size;
		item->modified_time = item->doc->disk_modified_time();
		note_content_changed();
		apply_spell_check_mode(item->doc);
		restore_place(item, place);
		if (place.active)
		{
			if (res.added + res.removed > 0)
				set_message(std::format("{} changed on disk and was read again (+{} / -{} lines).", item->name,
				                        res.added, res.removed));
			else set_message(std::format("{} changed on disk and was read again.", item->name));
		}
		if (_changes_shown && _changes_item == item) refresh_changes();
		refresh_minimap_markers();
		invalidate(invalid::doc | invalid::app_title | invalid::files_populate | invalid::sidebar_overview);
	});
}

void app_state::describe_disk_conflict(const index_item& item)
{
	if (item.missing_on_disk)
		set_message(std::format("{} was deleted on disk; your copy is kept, and Save writes it back.", item.name));
	else
		set_message(std::format("{} changed on disk; your edits are kept. Right-click to compare, or to reload it.",
		                        item.name));
}

bool app_state::can_reload_from_disk() const
{
	const auto item = active_item();
	return item && !item->is_folder && item->doc && !item->missing_on_disk && item->doc->disk_modified_time() > 1 &&
	       item->path.is_save_valid();
}

void app_state::reload_from_disk()
{
	const auto item = active_item();
	if (!can_reload_from_disk()) return;
	if (item->doc->is_modified() &&
	    ask(std::format("Throw away your edits to {} and read it again from disk?", item->name), 2) !=
	        static_cast<int>(platform::message_box_result::yes))
		return;
	// What there was to compare is gone with the edits
	if (_changes_shown && _changes_against_disk && _changes_item == item) close_changes();
	reload_document(item, true);
}

app_state::document_place app_state::place_of(const index_item_ptr& item) const
{
	document_place place;
	place.active = item && item == active_item() && _doc_view;
	if (place.active) place.scroll = _doc_view->scroll_offset().y;
	return place;
}

void app_state::restore_place(const index_item_ptr& item, const document_place& place)
{
	// The text the view measured is gone: it measures what replaced it, then scrolls back where it was
	if (!place.active || item != active_item() || !_doc_view || !item->doc) return;
	_doc_view->set_buffer(item->doc, highlight_for(item->doc));
	_doc_view->layout();
	_doc_view->recalc_vert_scrollbar();
	_doc_view->scroll_to_pixel(place.scroll);
	invalidate(invalid::doc | invalid::doc_caret);
}
