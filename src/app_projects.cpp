// app_projects.cpp — The projects the folder holds, each a row in the Files panel: found off the UI thread from the
// manifests the folder index lists, and run, built, tested or given a console in a window of the system's own, where
// its output stays the console's. Rethinkify starts the console and nothing else; what runs is the user's to watch.

#include "pch.h"

#include "app_state.h"
#include "quick_open.h"
#include "util.h"
#include "view_list_files.h"

namespace
{
	constexpr uint64_t max_manifest_bytes = 256 * 1024;
	constexpr int max_manifest_depth = 5;

	std::string read_small_text(const core::file_path& path)
	{
		const auto handle = platform::open_file(path, platform::file_open_mode::read);
		if (!handle) return {};
		const auto size = handle->size();
		if (size == 0 || size > max_manifest_bytes) return {};
		std::string text(static_cast<size_t>(size), '\0');
		text.resize(handle->read(reinterpret_cast<uint8_t*>(text.data()), static_cast<uint32_t>(size)));
		return text;
	}

	// The manifests the index lists, down to the depth a project can be nested at
	void collect_manifests(const index_item_ptr& item, const int depth, std::vector<core::file_path>& out)
	{
		if (!item || item->is_deleted) return;
		for (const auto& child : item->children)
		{
			if (!child || child->is_deleted) continue;
			if (child->is_folder)
			{
				if (depth < max_manifest_depth && !child->lazy) collect_manifests(child, depth + 1, out);
			}
			else if (projects::is_manifest_name(child->path.name().sv())) out.push_back(child->path);
		}
	}

	// The same from the disk, for /projects, which has no index: what a walk finds, build output and dot folders left
	// out
	void walk_manifests(const core::folder_path& folder, const int depth, std::vector<core::file_path>& out)
	{
		auto contents = platform::iterate_file_items(folder, false);
		if (!contents.success) return;
		for (const auto& f : contents.files)
			if (projects::is_manifest_name(f.name.sv())) out.push_back(folder.combine_file(f.name.sv()));
		if (depth >= max_manifest_depth) return;
		for (const auto& f : contents.folders)
		{
			const auto name = f.name.sv();
			if (name.empty() || name.front() == '.' || workspace::is_artifact_folder(name)) continue;
			walk_manifests(folder.combine(name), depth + 1, out);
		}
	}

	// A file or a folder: detection asks after both, a Python project's tests/ among them
	bool exists_on_disk(const core::file_path& path)
	{
		return platform::exists(path) || platform::is_directory(path);
	}

	std::string_view action_name(const app_state::project_action action)
	{
		switch (action)
		{
		case app_state::project_action::run: return "Run";
		case app_state::project_action::build: return "Build";
		case app_state::project_action::test: return "Test";
		case app_state::project_action::console: return "Console";
		}
		return {};
	}

	projects::shell host_shell()
	{
		return windows_host ? projects::shell::powershell : projects::shell::sh;
	}
}

void app_state::detect_projects()
{
	const auto root = root_item();
	if (!root || root->path.is_empty())
	{
		_projects.clear();
		invalidate(invalid::sidebar_overview);
		return;
	}

	projects::detect_input in;
	if (_repos.empty())
	{
		in.repositories.push_back(root->path);
		in.repository_names.push_back(root->name);
	}
	for (const auto& r : _repos)
	{
		in.repositories.push_back(r.path);
		in.repository_names.push_back(r.name);
	}
	collect_manifests(root, 0, in.manifests);
	in.sh = host_shell();

	const auto generation = ++_projects_generation;
	in_background([in = std::move(in)] { return projects::detect(in, read_small_text, exists_on_disk); },
	              [this, generation](std::vector<projects::project> found)
	{
		if (generation != _projects_generation) return;
		_projects = std::move(found);
		invalidate(invalid::sidebar_overview | invalid::files_populate);
		update_bars();
	});
}

int app_state::document_project() const
{
	const auto item = active_item();
	if (!item || item->path.is_empty()) return -1;
	// The innermost project whose folder holds the document
	int best = -1;
	size_t best_length = 0;
	for (size_t i = 0; i < _projects.size(); ++i)
	{
		const auto& folder = _projects[i].folder;
		if (!workspace::contains(folder, item->path) || folder.str().size() < best_length) continue;
		best = static_cast<int>(i);
		best_length = folder.str().size();
	}
	return best;
}

std::string app_state::project_command(const projects::project& p, const project_action action)
{
	std::string command;
	switch (action)
	{
	case project_action::run:
		if (const auto it = _run_overrides.find(p.folder.str()); it != _run_overrides.end()) command = it->second;
		else command = p.run;
		break;
	case project_action::build: command = p.build; break;
	case project_action::test: command = p.test; break;
	case project_action::console: return {};
	}
	// A CMake preset that compiles with cl needs Visual Studio's environment in the console first
	if (!command.empty() && p.needs_msvc && windows_host)
	{
		if (!std::exchange(_vs_searched, true)) _vs_install = cmake::find_vs_installation();
		if (!_vs_install.is_empty()) command = projects::msvc_prefix(_vs_install, p.msvc_arch) + command;
	}
	return command;
}

bool app_state::can_run_project(const project_action action) const
{
	const auto index = document_project();
	if (index < 0) return false;
	const auto& p = _projects[static_cast<size_t>(index)];
	switch (action)
	{
	case project_action::run: return !p.run.empty() || _run_overrides.contains(p.folder.str());
	case project_action::build: return !p.build.empty();
	case project_action::test: return !p.test.empty();
	case project_action::console: return true;
	}
	return false;
}

void app_state::run_project(const size_t index, const project_action action)
{
	if (index >= _projects.size()) return;
	const auto p = _projects[index];
	const auto command = project_command(p, action);
	if (action != project_action::console && command.empty())
	{
		set_message(std::format("{} has no {} command.", p.name, core::to_lower(action_name(action))));
		return;
	}
	// CMake writes the File API reply that Run finds its executable through only where a query was there first
	if (p.type == projects::kind::cmake && action != project_action::console)
		if (const auto project = cmake::discover_project(p.folder);
		    const auto* cfg = project.default_configure_preset())
			if (!cfg->binary_dir.empty()) (void)cmake::ensure_file_api_query(core::file_path{cfg->binary_dir});
	const auto title = std::format("{} \xE2\x80\x94 {}", p.name, action_name(action));
	if (!open_terminal(core::folder_path{p.folder.str()}, command, title))
	{
		set_message(_agent ? "A console was not opened: the agent session has not been allowed to launch programs."
		                   : "No console could be started: Windows Terminal, PowerShell or a terminal was not found.");
		return;
	}
	set_message(command.empty() ? std::format("Opened a console in {}.", p.folder.str())
	                            : std::format("Opened a console in {} running: {}", p.folder.str(),
	                                          action == project_action::run && _run_overrides.contains(p.folder.str())
	                                              ? _run_overrides.at(p.folder.str())
	                                          : action == project_action::run   ? p.run
	                                          : action == project_action::build ? p.build
	                                                                            : p.test));
}

std::vector<ui::command_ptr> app_state::project_menu(const size_t index)
{
	std::vector<ui::command_ptr> items;
	if (index >= _projects.size()) return items;
	const auto& p = _projects[index];
	const auto add =
		[&](const std::string_view text, const project_action action, const icon_index icon, const bool enabled)
	{
		auto item = make_ui_command(text, [this, index, action] { run_project(index, action); }, enabled);
		item->icon = icon;
		items.push_back(std::move(item));
	};
	const auto has_run = !p.run.empty() || _run_overrides.contains(p.folder.str());
	add("&Run", project_action::run, icon_index::run, has_run);
	add("&Build", project_action::build, icon_index::build, !p.build.empty());
	add("&Test", project_action::test, icon_index::test, !p.test.empty());
	add("Open &Console", project_action::console, icon_index::console, true);
	items.push_back(make_ui_separator());
	auto edit = make_ui_command("&Edit Run Command...", [this, index] { edit_run_command(index); });
	edit->icon = icon_index::rename;
	items.push_back(std::move(edit));
	const auto folder = p.folder;
	auto reveal = make_ui_command(std::string(reveal_menu_text()),
	                              [folder] { platform::show_in_file_browser(core::folder_path{folder.str()}); });
	reveal->icon = icon_index::reveal;
	items.push_back(std::move(reveal));
	auto show = make_ui_command("Show in &Files", [this, folder] { show_folder_in_files(folder); });
	show->icon = icon_index::folder;
	items.push_back(std::move(show));
	if (!p.detail.empty())
	{
		items.push_back(make_ui_separator());
		items.push_back(make_ui_command(ui::escape_mnemonic(p.detail), {}, false));
	}
	return items;
}

std::vector<ui::command_ptr> app_state::project_submenu()
{
	std::vector<ui::command_ptr> items{command_menu_item(command_id::project_run),
	                                   command_menu_item(command_id::project_build),
	                                   command_menu_item(command_id::project_test),
	                                   command_menu_item(command_id::project_console)};
	if (_projects.empty())
	{
		items.push_back(make_ui_separator());
		items.push_back(make_ui_command("(No project found in this folder)", {}, false));
		return items;
	}
	items.push_back(make_ui_separator());
	constexpr size_t max_listed = 24;
	for (size_t i = 0; i < std::min(_projects.size(), max_listed); ++i)
	{
		const auto& p = _projects[i];
		auto item = make_ui_command(std::format("{} ({})", ui::escape_mnemonic(p.name), projects::kind_name(p.type)));
		item->icon = icon_index::console;
		item->menu = [this, i]
		{
			return project_menu(i);
		};
		items.push_back(std::move(item));
	}
	return items;
}

void app_state::edit_run_command(const size_t index)
{
	if (index >= _projects.size()) return;
	const auto& p = _projects[index];
	const auto override_it = _run_overrides.find(p.folder.str());
	const auto current = override_it != _run_overrides.end() ? override_it->second : p.run;
	open_address(quick_open::text_entry(*this, std::format("The command that runs {}", p.name),
	                                    std::format("Run {} with this; empty for the command worked out: {}", p.name,
	                                                p.run.empty() ? std::string("none") : p.run),
	                                    [folder = p.folder.str(), name = p.name](app_state& app,
	                                                                             const std::string& text)
	{
		if (text.empty()) app._run_overrides.erase(folder);
		else app._run_overrides[folder] = text;
		app.set_message(text.empty() ? std::format("{} runs with the command worked out again.", name)
		                             : std::format("{} now runs with: {}", name, text));
		app.invalidate(invalid::sidebar_overview);
	}),
	             current);
}

int app_state::print_projects(const std::string_view folder)
{
	const auto root = folder.empty() ? platform::current_directory() : core::folder_path{std::string(folder)};
	const core::file_path root_path{std::string(root.text().sv())};
	projects::detect_input in;
	for (const auto& r : workspace::find_repositories(root_path))
	{
		in.repositories.push_back(r.path);
		in.repository_names.push_back(r.name);
	}
	if (in.repositories.empty())
	{
		in.repositories.push_back(root_path);
		in.repository_names.emplace_back(root_path.name().sv());
	}
	walk_manifests(root, 0, in.manifests);
	in.sh = host_shell();
	const auto found = projects::detect(in, read_small_text, exists_on_disk);

	std::string out = std::format("Folder: {}\n{} projects\n", root_path.str(), found.size());
	for (const auto& p : found)
	{
		out += std::format("\n{} ({}) in {}\n", p.name, projects::kind_name(p.type), p.folder.str());
		if (!p.detail.empty()) out += std::format("  {}\n", p.detail);
		if (!p.run.empty()) out += std::format("  run:   {}\n", p.run);
		if (!p.build.empty()) out += std::format("  build: {}\n", p.build);
		if (!p.test.empty()) out += std::format("  test:  {}\n", p.test);
		if (p.needs_msvc) out += std::format("  needs Visual Studio's environment ({})\n", p.msvc_arch);
	}
	platform::write_stdout(out);
	return 0;
}
