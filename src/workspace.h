// workspace.h — What a folder opened in dde holds: one repository, or a workspace of them - a folder whose own
// subfolders are repositories, as a checkout of several projects side by side is - and each repository's git branch
// and changes, which git status reports. git runs read-only: no index refresh is written back, no file-system monitor
// is started, and nothing of the project's own runs.

#pragma once

#include "dd_project.h"

namespace git
{
	// What git says of one path in the working tree against HEAD: how it changed, and by how many lines
	struct file_status
	{
		// From the repository's top, '/' between its parts, as git writes it; an untracked folder's ends in '/'
		std::string path;
		// M modified, A added, D deleted, R renamed, C copied, T its type changed, U untracked, ! unmerged
		char code = 'M';
		// Lines added and removed, -1 where git counted none: an untracked or a binary file
		int added = -1;
		int removed = -1;
	};

	// What changed in a folder, summed over everything below it
	struct folder_status
	{
		int files = 0;
		int added = 0;
		int removed = 0;
	};

	struct status
	{
		// The branch checked out; "(detached)" when HEAD names a commit rather than a branch.
		std::string branch;
		std::string upstream;
		int ahead = 0;
		int behind = 0;
		// Files changed, renamed or copied, and those with unresolved conflicts.
		int changed = 0;
		int untracked = 0;
		// Every path git reports, in path order once finished
		std::vector<file_status> files;
		// The totals of each folder holding a change, by its path from the repository's top with no trailing '/':
		// the repository's own under ""
		std::unordered_map<std::string, folder_status> folders;

		[[nodiscard]] int changes() const { return changed + untracked; }
		// A path's status: its own, or that of an untracked folder holding it
		[[nodiscard]] const file_status* find(std::string_view path) const;
		[[nodiscard]] const folder_status* folder(std::string_view path) const;
		// Takes the line counts git diff --numstat gave, as path and counts, sorts the paths and sums the folders
		void finish(std::span<const file_status> counts = {});
	};

	// Reads `git status --porcelain=v2 --branch` a line at a time, as the reader threads deliver it.
	class status_parser
	{
	public:
		void line(std::string_view text);
		[[nodiscard]] const status& result() const { return _status; }
		[[nodiscard]] status& result() { return _status; }

	private:
		status _status;
	};

	[[nodiscard]] status parse_status(std::string_view text);

	// Reads `git diff --numstat` a line at a time: lines added, removed and the path, a binary file's counts '-'
	class numstat_parser
	{
	public:
		void line(std::string_view text);
		[[nodiscard]] const std::vector<file_status>& result() const { return _counts; }

	private:
		std::vector<file_status> _counts;
	};

	// A path as git writes one it quotes - in double quotes, with C's escapes - or as it is when it is not quoted
	[[nodiscard]] std::string unquote_path(std::string_view text);

	// Whether a folder is on a Windows drive as WSL mounts one, /mnt/c/...: a checkout Git for Windows made, whose
	// working files have the line endings its own default, core.autocrlf=true, gave them.
	[[nodiscard]] bool on_windows_drive(std::string_view folder);

	// git's arguments for a status of repo that writes nothing: --no-optional-locks keeps it from refreshing the
	// index, and core.fsmonitor=false from starting a monitor a repository's configuration names. On a Windows drive
	// under WSL, core.autocrlf=true compares the working files as Git for Windows does; with WSL's own configuration
	// every file Git for Windows checked out with CRLF would count as changed. core.quotePath=false writes a path in
	// UTF-8 rather than octal escapes.
	[[nodiscard]] std::vector<std::string> status_arguments(const core::file_path& repo);

	// The lines each changed file gains and loses against HEAD, read as status is and running nothing a repository
	// configures: no external diff and no text conversion
	[[nodiscard]] std::vector<std::string> numstat_arguments(const core::file_path& repo);

	// A file's text as HEAD has it, path from the repository's top: the blob itself, with no filter or conversion
	[[nodiscard]] std::vector<std::string> show_arguments(const core::file_path& repo, std::string_view path);

	// Runs git status for repositories, a few at a time, and then git diff --numstat for the line counts. The
	// platform's reader threads take their output and hand back whole lines, so the UI thread only parses a line.
	class status_runner
	{
	public:
		static constexpr size_t parallel = 3;

		// Injectable, so unit tests never start git.
		tools::runner::spawn_function spawn = platform::spawn_child_process;
		core::file_path git;
		// What git said of a repository; nullopt when it could not say - not a repository, or git failed.
		std::function<void(const core::file_path& repo, std::optional<status> result)> on_status;

		status_runner() = default;
		~status_runner();
		status_runner(const status_runner&) = delete;
		status_runner& operator=(const status_runner&) = delete;

		// Asked again while it runs, a repository is read once more when it finishes, so a burst of saves costs two.
		void queue(const core::file_path& repo);
		// The workspace changed: what is running is stopped and what waits is dropped.
		void cancel_all();
		[[nodiscard]] bool busy() const { return !_running.empty() || !_waiting.empty(); }
		[[nodiscard]] size_t running() const { return _running.size(); }

	private:
		struct run
		{
			core::file_path repo;
			status_parser parser;
			numstat_parser counts;
			// Counting the lines, once status has answered
			bool counting = false;
			platform::child_process_ptr process;
			bool again = false;
		};

		void start_next();
		void start(run* r);
		void finished(run* r, int code);

		std::vector<std::unique_ptr<run>> _running;
		// Processes that have exited, kept until the next one does rather than destroyed in their own callback
		std::vector<platform::child_process_ptr> _retired;
		std::vector<core::file_path> _waiting;
	};
}

// A repository in the folder dde has open, what dd and git say of it, and the dd.psd1 it last read there.
struct repository
{
	core::file_path path;
	std::string name;
	// .git is beside it: a folder, or for a worktree or submodule a file.
	bool git = false;
	// dd.ps1 is beside it: dd, vendored with its .dd folder, or else a project's own script of that name, which dde
	// does not run.
	bool dd_script = false;
	bool dd = false;

	git::status status;
	bool status_known = false;

	// dd.psd1 as it was last read here, so coming back to the repository needs no probe.
	bool manifest_read = false;
	uint64_t manifest_time = 0;
	dd::project project;
};

namespace workspace
{
	// Whether a folder is a repository of its own: git's, or dd's.
	[[nodiscard]] bool is_repository(const core::file_path& folder);

	// The repositories a folder holds: itself when it is one, else each of its subfolders that is one, in name order.
	[[nodiscard]] std::vector<repository> find_repositories(const core::file_path& root);

	// Whether the folder is a workspace: not a repository itself, but holding some.
	[[nodiscard]] bool is_workspace(const core::file_path& root);

	// Reads what dd.ps1 is: dd's, its own .dd beside it, or a project's own script.
	void read_dd(repository& r);

	// Whether path is folder or inside it.
	[[nodiscard]] bool contains(const core::file_path& folder, const core::file_path& path);

	// The repository holding path, the innermost where they nest; -1 for none.
	[[nodiscard]] int repository_of(std::span<const repository> repos, const core::file_path& path);

	// "main · 3 changed", or empty while git has said nothing.
	[[nodiscard]] std::string describe_status(const repository& r);
}
