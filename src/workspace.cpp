// workspace.cpp — Finding the repositories in the folder dde has open, and reading git status for them.

#include "pch.h"
#include "workspace.h"

namespace git
{
	namespace
	{
		int parse_count(std::string_view text)
		{
			if (!text.empty() && (text.front() == '+' || text.front() == '-')) text.remove_prefix(1);
			auto value = 0;
			std::from_chars(text.data(), text.data() + text.size(), value);
			return value;
		}

		// The text after a number of space-separated fields
		std::string_view after_fields(std::string_view text, const int fields)
		{
			for (auto i = 0; i < fields; ++i)
			{
				const auto space = text.find(' ');
				if (space == std::string_view::npos) return {};
				text.remove_prefix(space + 1);
			}
			return text;
		}

		// What a row shows of an entry's two status letters, the index's and the working tree's: the working tree's
		// where it changed, the index's where only that did, as VS Code's explorer shows them
		char entry_code(const std::string_view xy)
		{
			if (xy.size() < 2) return 'M';
			const auto code = xy[1] != '.' ? xy[1] : xy[0];
			return code == '.' ? 'M' : code;
		}

		bool path_less(const file_status& l, const file_status& r)
		{
			return l.path < r.path;
		}
	}

	const file_status* status::find(const std::string_view path) const
	{
		const auto found = std::ranges::lower_bound(files, path, {}, [](const file_status& f) -> std::string_view
		{ return f.path; });
		if (found != files.end() && found->path == path) return &*found;

		// Inside an untracked folder git names only the folder, "scratch/"
		for (const auto& f : files)
			if (f.code == 'U' && f.path.ends_with('/') && path.starts_with(f.path)) return &f;
		return nullptr;
	}

	const folder_status* status::folder(const std::string_view path) const
	{
		const auto found = folders.find(std::string(path));
		return found == folders.end() ? nullptr : &found->second;
	}

	void status::finish(const std::span<const file_status> counts)
	{
		std::ranges::sort(files, path_less);

		for (const auto& c : counts)
		{
			const auto found = std::ranges::lower_bound(files, c, path_less);
			if (found == files.end() || found->path != c.path) continue;
			found->added = c.added;
			found->removed = c.removed;
		}

		folders.clear();
		for (const auto& f : files)
		{
			// The repository's top and every folder above the path
			auto end = f.path.ends_with('/') ? f.path.size() - 1 : f.path.rfind('/');
			for (;;)
			{
				auto& total = folders[end == std::string::npos ? std::string{} : f.path.substr(0, end)];
				++total.files;
				total.added += std::max(0, f.added);
				total.removed += std::max(0, f.removed);
				if (end == std::string::npos || end == 0) break;
				end = f.path.rfind('/', end - 1);
			}
		}
	}

	void status_parser::line(const std::string_view text)
	{
		if (text.starts_with("# branch.head ")) _status.branch = text.substr(14);
		else if (text.starts_with("# branch.upstream ")) _status.upstream = text.substr(18);
		else if (text.starts_with("# branch.ab "))
		{
			const auto counts = text.substr(12);
			const auto space = counts.find(' ');
			_status.ahead = parse_count(counts.substr(0, space));
			if (space != std::string_view::npos) _status.behind = parse_count(counts.substr(space + 1));
		}
		// Ordinary changes, renames and copies, and unmerged paths; then untracked files
		else if (text.starts_with("1 ") || text.starts_with("2 ") || text.starts_with("u "))
		{
			++_status.changed;
			const auto kind = text.front();
			auto path = after_fields(text, kind == '1' ? 8 : kind == '2' ? 9 : 10);
			// A rename gives its path, then a tab, then the path it had
			if (kind == '2') path = path.substr(0, path.find('\t'));
			if (!path.empty())
				_status.files.push_back({unquote_path(path), kind == 'u' ? '!' : entry_code(text.substr(2, 2))});
		}
		else if (text.starts_with("? "))
		{
			++_status.untracked;
			_status.files.push_back({unquote_path(text.substr(2)), 'U'});
		}
	}

	status parse_status(const std::string_view text)
	{
		status_parser parser;
		size_t start = 0;

		while (start < text.size())
		{
			auto end = text.find('\n', start);
			if (end == std::string_view::npos) end = text.size();
			auto line = text.substr(start, end - start);
			if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
			parser.line(line);
			start = end + 1;
		}

		auto result = parser.result();
		result.finish();
		return result;
	}

	void numstat_parser::line(const std::string_view text)
	{
		const auto first = text.find('\t');
		const auto second = first == std::string_view::npos ? first : text.find('\t', first + 1);
		if (second == std::string_view::npos) return;

		const auto count = [](const std::string_view field) { return field == "-" ? -1 : parse_count(field); };
		_counts.push_back({unquote_path(text.substr(second + 1)), 'M', count(text.substr(0, first)),
		                   count(text.substr(first + 1, second - first - 1))});
	}

	std::string unquote_path(const std::string_view text)
	{
		if (text.size() < 2 || text.front() != '"' || text.back() != '"') return std::string(text);

		std::string result;
		const auto inner = text.substr(1, text.size() - 2);
		for (size_t i = 0; i < inner.size(); ++i)
		{
			if (inner[i] != '\\' || i + 1 == inner.size())
			{
				result += inner[i];
				continue;
			}
			const auto c = inner[++i];
			if (c >= '0' && c <= '7')
			{
				// Three octal digits, a byte of the path's UTF-8
				auto value = 0;
				for (auto n = 0; n < 3 && i < inner.size() && inner[i] >= '0' && inner[i] <= '7'; ++n, ++i)
					value = value * 8 + (inner[i] - '0');
				--i;
				result += static_cast<char>(value);
			}
			else if (c == 't') result += '\t';
			else if (c == 'n') result += '\n';
			else if (c == 'r') result += '\r';
			else if (c == 'a') result += '\a';
			else if (c == 'b') result += '\b';
			else if (c == 'f') result += '\f';
			else if (c == 'v') result += '\v';
			else result += c;
		}
		return result;
	}

	bool on_windows_drive(const std::string_view folder)
	{
		// "/mnt/c" itself, or anything below it
		if (folder.size() < 6 || !folder.starts_with("/mnt/")) return false;
		const auto drive = folder[5];
		return ((drive >= 'a' && drive <= 'z') || (drive >= 'A' && drive <= 'Z')) &&
		       (folder.size() == 6 || folder[6] == '/');
	}

	namespace
	{
		// What every read starts with: no lock taken, no monitor started, paths in UTF-8 rather than escaped, and
		// under WSL on a Windows drive the line endings Git for Windows gave the files
		std::vector<std::string> read_only_prefix(const core::file_path& repo)
		{
			std::vector<std::string> args{"--no-optional-locks", "-c", "core.fsmonitor=false", "-c",
			                              "core.quotePath=false"};
			if (on_windows_drive(repo.str()))
			{
				args.emplace_back("-c");
				args.emplace_back("core.autocrlf=true");
			}
			return args;
		}
	}

	std::vector<std::string> status_arguments(const core::file_path& repo)
	{
		auto args = read_only_prefix(repo);
		for (const auto* arg : {"status", "--porcelain=v2", "--branch"}) args.emplace_back(arg);
		return args;
	}

	std::vector<std::string> numstat_arguments(const core::file_path& repo)
	{
		auto args = read_only_prefix(repo);
		for (const auto* arg : {"diff", "HEAD", "--numstat", "--no-renames", "--no-ext-diff", "--no-textconv",
		                        "--no-color"})
			args.emplace_back(arg);
		return args;
	}

	std::vector<std::string> show_arguments(const core::file_path& repo, const std::string_view path)
	{
		auto args = read_only_prefix(repo);
		args.emplace_back("cat-file");
		args.emplace_back("-p");
		args.push_back(std::format("HEAD:{}", path));
		return args;
	}

	status_runner::~status_runner()
	{
		cancel_all();
	}

	void status_runner::queue(const core::file_path& repo)
	{
		if (repo.is_empty()) return;

		if (const auto running = std::ranges::find_if(_running, [&](const auto& r) { return r->repo == repo; });
		    running != _running.end())
		{
			(*running)->again = true;
			return;
		}

		if (std::ranges::find(_waiting, repo) == _waiting.end()) _waiting.push_back(repo);
		start_next();
	}

	void status_runner::cancel_all()
	{
		_waiting.clear();

		// Taken out first: a process may say it has exited while it is being stopped, and is no longer one of these
		const auto stopping = std::move(_running);
		_running.clear();

		for (const auto& r : stopping)
			if (r->process) r->process->terminate();
	}

	void status_runner::start_next()
	{
		while (_running.size() < parallel && !_waiting.empty())
		{
			auto r = std::make_unique<run>();
			r->repo = _waiting.front();
			_waiting.erase(_waiting.begin());

			auto* const raw = r.get();
			_running.push_back(std::move(r));
			start(raw);
		}
	}

	void status_runner::start(run* r)
	{
		// The callbacks never outlive the process, which the run owns
		platform::child_process_callbacks callbacks;
		callbacks.on_stdout_line = [r](const std::string_view line)
		{
			if (r->counting) r->counts.line(line);
			else r->parser.line(line);
		};
		callbacks.on_stderr_line = [](std::string_view) {};
		callbacks.on_exit = [this, r](const int code)
		{
			finished(r, code);
		};

		const auto args = r->counting ? numstat_arguments(r->repo) : status_arguments(r->repo);
		r->process = spawn && !git.is_empty() ? spawn(git, args, r->repo, std::move(callbacks)) : nullptr;

		if (!r->process) finished(r, -1);
	}

	void status_runner::finished(run* r, const int code)
	{
		const auto found = std::ranges::find_if(_running, [r](const auto& running) { return running.get() == r; });
		if (found == _running.end()) return;

		// A process is not destroyed inside its own exit callback: it is kept until the next one has exited
		_retired.clear();
		if (r->process) _retired.push_back(std::move(r->process));

		// Status answered, so its lines are counted next; a repository with no commit yet has nothing to count against
		if (code == 0 && !r->counting)
		{
			r->counting = true;
			start(r);
			return;
		}

		auto retired = std::move(*found);
		_running.erase(found);

		std::optional<status> result;
		if (retired->counting)
		{
			result = std::move(retired->parser.result());
			result->finish(retired->counts.result());
		}

		const auto repo = retired->repo;
		const auto again = retired->again;
		if (on_status) on_status(repo, std::move(result));
		if (again) queue(repo);
		start_next();
	}
}

namespace workspace
{
	namespace
	{
		bool exists(const core::file_path& folder, const std::string_view name)
		{
			const auto path = core::folder_path{folder.str()}.combine_file(name);
			return platform::exists(path) || platform::is_directory(path);
		}

		repository make_repository(const core::file_path& path)
		{
			repository r;
			r.path = path;
			r.name = std::string(path.name().sv());
			r.git = exists(path, ".git");
			read_dd(r);
			return r;
		}
	}

	bool is_repository(const core::file_path& folder)
	{
		return !folder.is_empty() && (exists(folder, ".git") || exists(folder, "dd.ps1"));
	}

	void read_dd(repository& r)
	{
		r.dd_script = platform::exists(core::folder_path{r.path.str()}.combine_file("dd.ps1"));
		r.dd = r.dd_script && platform::exists(core::folder_path{r.path.str()}.combine(".dd").combine_file("core.ps1"));
	}

	std::vector<repository> find_repositories(const core::file_path& root)
	{
		std::vector<repository> result;
		if (root.is_empty() || !core::is_path(root.str()) || !platform::is_directory(root)) return result;

		if (is_repository(root))
		{
			result.push_back(make_repository(root));
			return result;
		}

		for (const auto& f : platform::iterate_file_items(core::folder_path{root.str()}, false).folders)
		{
			const auto path = core::folder_path{root.str()}.combine_file(f.name.sv());
			if (is_repository(path)) result.push_back(make_repository(path));
		}

		std::ranges::sort(result,
		                  [](const repository& l, const repository& r) { return core::icmp(l.name, r.name) < 0; });
		return result;
	}

	bool is_workspace(const core::file_path& root)
	{
		if (root.is_empty() || !core::is_path(root.str()) || is_repository(root) || !platform::is_directory(root))
			return false;

		for (const auto& f : platform::iterate_file_items(core::folder_path{root.str()}, false).folders)
			if (is_repository(core::folder_path{root.str()}.combine_file(f.name.sv()))) return true;

		return false;
	}

	bool contains(const core::file_path& folder, const core::file_path& path)
	{
		return !folder.is_empty() && core::folder_contains(folder.str(), path.str());
	}

	int repository_of(const std::span<const repository> repos, const core::file_path& path)
	{
		auto best = -1;
		size_t best_length = 0;

		for (size_t i = 0; i < repos.size(); ++i)
		{
			const auto length = repos[i].path.str().size();
			if (length > best_length && contains(repos[i].path, path))
			{
				best = static_cast<int>(i);
				best_length = length;
			}
		}

		return best;
	}

	std::string describe_status(const repository& r)
	{
		if (!r.status_known) return {};

		auto text = r.status.branch;
		if (r.status.changes() > 0) text += std::format(" \xC2\xB7 {} changed", r.status.changes());
		return text;
	}
}
