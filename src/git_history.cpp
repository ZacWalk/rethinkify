// git_history.cpp — Streaming read-only git log parser, churn aggregation and async multi-repo history runner.

#include "pch.h"
#include "git_history.h"
#include "workspace.h"

namespace git
{
	namespace
	{
		int32_t parse_i32(const std::string_view text)
		{
			int32_t v = 0;
			std::from_chars(text.data(), text.data() + text.size(), v);
			return v;
		}

		int64_t parse_i64(const std::string_view text)
		{
			int64_t v = 0;
			std::from_chars(text.data(), text.data() + text.size(), v);
			return v;
		}

		// Extracts dominant top-level folder (or filename) across a burst of commits for a concise bracket label.
		std::string burst_area_label(const repo_history& h, const uint32_t first_commit, const uint32_t last_commit)
		{
			std::unordered_map<std::string_view, uint32_t> counts;
			for (uint32_t ci = first_commit; ci < last_commit && ci < h.commits.size(); ++ci)
			{
				const auto& c = h.commits[ci];
				for (uint32_t ti = 0; ti < c.touch_count; ++ti)
				{
					const auto& p = h.paths[h.touches[c.first_touch + ti].path_id];
					const auto slash = p.find('/');
					const auto area = slash == std::string::npos ? std::string_view(p) : std::string_view(p).substr(0, slash);
					++counts[area];
				}
			}
			std::string_view best;
			uint32_t best_count = 0;
			for (const auto& [area, count] : counts)
			{
				if (count > best_count)
				{
					best = area;
					best_count = count;
				}
			}
			if (first_commit < h.commits.size() && !h.commits[first_commit].subject.empty())
			{
				const auto& subj = h.commits[first_commit].subject;
				if (last_commit - first_commit == 1) return subj.size() > 44 ? subj.substr(0, 41) + "..." : subj;
			}
			if (!best.empty()) return std::string(best);
			return h.repo_name;
		}
	}

	uint32_t repo_history::intern_path(const std::string_view rel_path)
	{
		if (const auto it = path_to_id.find(rel_path); it != path_to_id.end()) return it->second;
		const auto id = static_cast<uint32_t>(paths.size());
		paths.emplace_back(rel_path);
		path_to_id.emplace(paths.back(), id);
		return id;
	}

	const file_churn* repo_history::find_churn(const std::string_view rel_path) const
	{
		const auto it = path_to_id.find(rel_path);
		if (it == path_to_id.end() || it->second >= churn.size()) return nullptr;
		return &churn[it->second];
	}

	const day_activity* repo_history::find_day(const uint32_t day) const
	{
		const auto it = std::ranges::lower_bound(days, day, std::greater<>{}, &day_activity::day);
		if (it == days.end() || it->day != day) return nullptr;
		return &*it;
	}

	void repo_history::finalize(const uint32_t today)
	{
		churn.assign(paths.size(), {});
		days.clear();
		bursts.clear();
		if (commits.empty()) return;

		// Ensure newest-first ordering by day then timestamp.
		std::ranges::stable_sort(commits, [](const commit_entry& a, const commit_entry& b)
		{ return a.timestamp > b.timestamp; });

		const uint32_t cutoff_90d = today > 90 ? today - 90 : 0;

		for (const auto& c : commits)
		{
			for (uint32_t i = 0; i < c.touch_count; ++i)
			{
				const auto& t = touches[c.first_touch + i];
				auto& fc = churn[t.path_id];
				++fc.commits;
				if (c.day >= cutoff_90d) ++fc.recent_commits_90d;
				fc.added += std::max<int32_t>(0, t.added);
				fc.removed += std::max<int32_t>(0, t.removed);
				if (fc.first_day == 0 || c.day < fc.first_day) fc.first_day = c.day;
				if (c.day > fc.last_day) fc.last_day = c.day;
			}
		}

		// Group consecutive commits sharing the same calendar day into day_activity rows.
		std::unordered_set<uint32_t> day_files;
		for (uint32_t ci = 0; ci < static_cast<uint32_t>(commits.size());)
		{
			const auto day = commits[ci].day;
			day_activity da;
			da.day = day;
			da.first_commit = ci;
			day_files.clear();

			while (ci < static_cast<uint32_t>(commits.size()) && commits[ci].day == day)
			{
				const auto& c = commits[ci];
				++da.commits;
				da.added += c.total_added;
				da.removed += c.total_removed;
				for (uint32_t ti = 0; ti < c.touch_count; ++ti)
				{
					const auto pid = touches[c.first_touch + ti].path_id;
					if (day_files.insert(pid).second)
					{
						const auto& p = paths[pid];
						const auto slash = p.rfind('/');
						const auto fname = slash == std::string::npos ? std::string_view(p) : std::string_view(p).substr(slash + 1);
						++da.category_touches[static_cast<size_t>(code::classify_file(fname))];
					}
				}
				++ci;
			}
			da.commit_count = ci - da.first_commit;
			da.files_touched = static_cast<uint32_t>(day_files.size());
			days.push_back(da);
		}

		// Detect semantic change bursts ("Trips" equivalent): contiguous active days separated by <= 2 quiet days
		// with meaningful work (>= 2 commits or >= 40 changed lines).
		for (size_t di = 0; di < days.size();)
		{
			size_t end = di + 1;
			while (end < days.size() && days[end - 1].day >= days[end].day &&
			       days[end - 1].day - days[end].day <= 2)
				++end;

			uint32_t total_commits = 0;
			int64_t total_added = 0;
			int64_t total_removed = 0;
			day_files.clear();
			const uint32_t first_ci = days[di].first_commit;
			const uint32_t last_ci = days[end - 1].first_commit + days[end - 1].commit_count;

			for (size_t k = di; k < end; ++k)
			{
				total_commits += days[k].commits;
				total_added += days[k].added;
				total_removed += days[k].removed;
			}
			for (uint32_t ci = first_ci; ci < last_ci && ci < commits.size(); ++ci)
				for (uint32_t ti = 0; ti < commits[ci].touch_count; ++ti)
					day_files.insert(touches[commits[ci].first_touch + ti].path_id);

			if (total_commits >= 2 || total_added + total_removed >= 40)
			{
				change_burst b;
				b.last_day = days[di].day;
				b.first_day = days[end - 1].day;
				b.commits = total_commits;
				b.files_touched = static_cast<uint32_t>(day_files.size());
				b.added = total_added;
				b.removed = total_removed;
				b.label = burst_area_label(*this, first_ci, last_ci);
				b.newest_hash = commits[first_ci].hash;
				b.oldest_hash = commits[last_ci - 1].hash;
				bursts.push_back(std::move(b));
			}
			di = end;
		}

		// Mine Temporal / Change Coupling directly from already-parsed commits (zero extra git commands).
		// Skip huge bulk commits (> 25 files, e.g. clang-format sweeps) to eliminate false-positive co-changes.
		temporal_couples.clear();
		sum_of_coupling.assign(paths.size(), 0u);
		std::unordered_map<uint64_t, uint32_t> pair_counts;
		std::vector<uint32_t> uniq;
		uniq.reserve(32);

		for (const auto& c : commits)
		{
			if (c.touch_count < 2 || c.touch_count > 25) continue;
			uniq.clear();
			for (uint32_t i = 0; i < c.touch_count; ++i) uniq.push_back(touches[c.first_touch + i].path_id);
			std::ranges::sort(uniq);
			uniq.erase(std::unique(uniq.begin(), uniq.end()), uniq.end());
			if (uniq.size() < 2) continue;

			for (size_t i = 0; i < uniq.size(); ++i)
			{
				for (size_t j = i + 1; j < uniq.size(); ++j)
				{
					const uint64_t key = (static_cast<uint64_t>(uniq[i]) << 32) | uniq[j];
					++pair_counts[key];
				}
			}
		}

		for (const auto& [key, shared] : pair_counts)
		{
			if (shared < 3) continue;
			const uint32_t a = static_cast<uint32_t>(key >> 32);
			const uint32_t b = static_cast<uint32_t>(key & 0xFFFFFFFFu);
			if (a >= churn.size() || b >= churn.size()) continue;
			const uint32_t denom = std::min(churn[a].commits, churn[b].commits);
			if (denom == 0) continue;
			const float strength = static_cast<float>(shared) / static_cast<float>(denom);
			if (strength >= 0.40f)
			{
				temporal_couples.push_back({a, b, static_cast<uint16_t>(std::min<uint32_t>(shared, 65535u)), strength});
				sum_of_coupling[a] += shared;
				sum_of_coupling[b] += shared;
			}
		}
		std::ranges::sort(temporal_couples, [](const temporal_couple& x, const temporal_couple& y)
		{ return x.shared_commits > y.shared_commits || (x.shared_commits == y.shared_commits && x.strength > y.strength); });
		if (temporal_couples.size() > 256) temporal_couples.resize(256);
	}

	history_parser::history_parser(core::file_path repo, std::string name)
	{
		_history.repo_path = std::move(repo);
		_history.repo_name = std::move(name);
	}

	void history_parser::line(std::string_view text)
	{
		while (!text.empty() && (text.back() == '\r' || text.back() == '\n')) text.remove_suffix(1);
		if (text.empty()) return;

		if (text.front() == '@')
		{
			text.remove_prefix(1);
			const auto t1 = text.find('\t');
			if (t1 == std::string_view::npos) return;
			const auto t2 = text.find('\t', t1 + 1);
			if (t2 == std::string_view::npos) return;
			const auto t3 = text.find('\t', t2 + 1);

			commit_entry c;
			c.hash = std::string(text.substr(0, std::min<size_t>(t1, 12)));
			c.timestamp = parse_i64(text.substr(t1 + 1, t2 - t1 - 1));
			c.day = code::unix_to_day(c.timestamp);
			if (t3 != std::string_view::npos)
			{
				c.author = std::string(text.substr(t2 + 1, t3 - t2 - 1));
				c.subject = std::string(text.substr(t3 + 1));
			}
			else c.author = std::string(text.substr(t2 + 1));
			c.first_touch = static_cast<uint32_t>(_history.touches.size());
			_history.commits.push_back(std::move(c));
			return;
		}

		if (_history.commits.empty()) return;
		const auto t1 = text.find('\t');
		const auto t2 = t1 == std::string_view::npos ? t1 : text.find('\t', t1 + 1);
		if (t2 == std::string_view::npos) return;

		const auto add_sv = text.substr(0, t1);
		const auto rem_sv = text.substr(t1 + 1, t2 - t1 - 1);
		const auto raw_path = unquote_path(text.substr(t2 + 1));
		if (raw_path.empty()) return;

		const int32_t added = add_sv == "-" ? 0 : parse_i32(add_sv);
		const int32_t removed = rem_sv == "-" ? 0 : parse_i32(rem_sv);

		auto& current = _history.commits.back();
		const auto pid = _history.intern_path(raw_path);
		_history.touches.push_back({pid, added, removed});
		++current.touch_count;
		current.total_added += added;
		current.total_removed += removed;
	}

	repo_history history_parser::finish(const uint32_t max_count, const uint32_t today)
	{
		_history.truncated = max_count > 0 && _history.commits.size() >= max_count;
		_history.finalize(today);
		return std::move(_history);
	}

	repo_history parse_history(const std::string_view text, const core::file_path& repo, std::string name,
	                           const uint32_t today)
	{
		history_parser parser(repo, std::move(name));
		size_t start = 0;
		while (start < text.size())
		{
			auto end = text.find('\n', start);
			if (end == std::string_view::npos) end = text.size();
			parser.line(text.substr(start, end - start));
			start = end + 1;
		}
		return parser.finish(0, today);
	}

	std::vector<std::string> log_arguments(const core::file_path& repo, const uint32_t max_commits,
	                                       const std::string_view since)
	{
		std::vector<std::string> args = {
			"--no-optional-locks",
			"-c",
			"core.fsmonitor=false",
			"-c",
			"core.quotePath=false",
			"-c",
			"diff.renames=false",
			"-C",
			repo.str(),
			"log",
			"--no-merges",
			std::format("--max-count={}", max_commits),
			"--numstat",
			"--format=@%H%x09%ct%x09%an%x09%s",
		};
		if (!since.empty()) args.push_back(std::format("--since={}", since));
		return args;
	}

	history_runner::~history_runner()
	{
		cancel_all();
	}

	void history_runner::queue(const core::file_path& repo, std::string name)
	{
		for (const auto& j : _running)
			if (j->repo == repo)
			{
				j->again = true;
				return;
			}
		for (const auto& w : _waiting)
			if (w.first == repo) return;
		_waiting.emplace_back(repo, std::move(name));
		start_next();
	}

	void history_runner::cancel_all()
	{
		_waiting.clear();
		for (const auto& j : _running)
			if (j->process) j->process->terminate();
		_running.clear();
		_retired.clear();
	}

	void history_runner::start_next()
	{
		while (_running.size() < parallel && !_waiting.empty())
		{
			auto next = std::move(_waiting.front());
			_waiting.erase(_waiting.begin());
			auto j = std::make_unique<job>();
			j->repo = std::move(next.first);
			j->name = std::move(next.second);
			auto* const ptr = j.get();
			_running.push_back(std::move(j));
			start(ptr);
		}
	}

	void history_runner::start(job* const j)
	{
		if (git.is_empty() || !spawn)
		{
			finished(j, -1);
			return;
		}
		j->parser = history_parser(j->repo, j->name);
		platform::child_process_callbacks cb;
		cb.on_stdout_line = [j](const std::string_view line) { j->parser.line(line); };
		cb.on_stderr_line = [](std::string_view) {};
		cb.on_exit = [this, j](const int code) { finished(j, code); };
		j->process = spawn(git, log_arguments(j->repo, max_commits), j->repo, std::move(cb), {});
		if (!j->process) finished(j, -1);
	}

	void history_runner::finished(job* const j, const int code)
	{
		_retired.clear();
		const auto it = std::ranges::find_if(_running, [j](const std::unique_ptr<job>& p) { return p.get() == j; });
		if (it == _running.end()) return;

		auto owned = std::move(*it);
		_running.erase(it);
		if (owned->process) _retired.push_back(std::move(owned->process));

		const auto repo = owned->repo;
		const auto name = owned->name;
		const auto again = owned->again;
		std::optional<repo_history> result;
		if (code == 0) result = owned->parser.finish(max_commits);

		if (on_history) on_history(repo, std::move(result));
		if (again) _waiting.emplace_back(repo, name);
		start_next();
	}
}
