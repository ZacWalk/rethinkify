// review_audit.cpp — The review run over a repository's recent commits, each against its first parent, and the report
// /audit makes of it: the findings by kind, every warning, and a few cautions of each kind, commit by commit

#include "pch.h"

#include "review_audit.h"
#include "libdesktop/core/json_writer.h"

namespace review
{
	namespace
	{
		std::string_view level_name(const level l)
		{
			return l == level::warning ? "warning" : l == level::caution ? "caution" : "info";
		}

		std::string short_hash(const std::string& hash)
		{
			return hash.substr(0, std::min<size_t>(hash.size(), 9));
		}

		// A line of a commit's subject or a finding's evidence, kept to one line of the report
		std::string one_line(const std::string_view text, const size_t limit)
		{
			std::string out;
			for (const auto c : text)
			{
				if (out.size() >= limit)
				{
					out += "...";
					break;
				}
				out += c == '\n' || c == '\r' || c == '\t' ? ' ' : c;
			}
			return out;
		}

		core::file_path in_repository(const core::folder_path& repo, const std::string_view rel)
		{
			const auto slash = rel.find_last_of('/');
			if (slash == std::string_view::npos) return repo.combine_file(rel);
			return repo.combine(rel.substr(0, slash)).combine_file(rel.substr(slash + 1));
		}

		struct located
		{
			const commit_review* commit = nullptr;
			const file_entry* file = nullptr;
			const signal* found = nullptr;
		};

		std::string describe(const located& l)
		{
			auto out = std::format("`{}", l.file->rel_path);
			if (l.found->line >= 0) out += std::format(":{}", l.found->line + 1);
			out += std::format("` {}: {}", kind_name(l.found->kind), one_line(l.found->message, 160));
			if (!l.found->evidence.empty()) out += std::format(" - `{}`", one_line(l.found->evidence, 100));
			return out;
		}
	}

	std::vector<commit_review> review_commits(const git::repo_history& history, const trends::object_reader& read,
	                                          const audit_limits& lim, const audit_context& actx)
	{
		std::vector<commit_review> out;
		if (!read) return out;
		const auto count = std::min(lim.max_commits, history.commits.size());
		const core::folder_path repo{history.repo_path.str()};
		for (size_t ci = 0; ci < count; ++ci)
		{
			const auto& c = history.commits[ci];
			if (c.hash.empty()) continue;
			if (std::ranges::any_of(actx.roots, [&](const std::string& r)
			{ return !r.empty() && (r.starts_with(c.hash) || c.hash.starts_with(r)); }))
				continue;
			const auto parent = c.hash + "^";

			std::vector<candidate> candidates;
			for (uint32_t ti = 0; ti < c.touch_count && candidates.size() < lim.max_files_per_commit; ++ti)
			{
				const auto& t = history.touches[c.first_touch + ti];
				const auto& rel = history.paths[t.path_id];
				const auto slash = rel.find_last_of('/');
				const auto name = slash == std::string::npos ? std::string_view(rel)
				                                             : std::string_view(rel).substr(slash + 1);
				// Code and the manifests a dependency is added in; a binary file's counts, or a mode changed alone,
				// have no lines on either side
				if (code::language_of(rel) == code::source_lang::none && !deps::is_dependency_manifest(name)) continue;
				if (t.added == 0 && t.removed == 0) continue;

				auto after = read(c.hash, rel);
				auto before = read(parent, rel);
				// A side git does not give is the file's absence only where numstat counts no lines on it
				if (!after && t.added > 0) continue;
				if (!before && t.removed > 0) continue;
				candidate cand;
				cand.path = in_repository(repo, rel);
				cand.rel_path = rel;
				cand.repo_name = history.repo_name;
				cand.code = !before ? 'A' : !after ? 'D' : 'M';
				cand.too_large = (after && after->size() > lim.max_file_bytes) ||
				                 (before && before->size() > lim.max_file_bytes);
				if (!cand.too_large)
				{
					cand.baseline = std::move(before);
					cand.current = std::move(after);
				}
				candidates.push_back(std::move(cand));
			}
			if (candidates.empty()) continue;

			change_context ctx;
			ctx.tests_referencing = actx.tests_referencing;
			ctx.report_untested = false;

			commit_review r;
			r.repository = history.repo_name;
			r.hash = c.hash;
			r.author = c.author;
			r.subject = c.subject;
			r.day = c.day;
			r.result = analyse(candidates, ctx);
			out.push_back(std::move(r));
		}
		return out;
	}

	std::string audit_markdown(const std::span<const commit_review> reviews, const std::string_view folder,
	                           const size_t repositories, const double seconds)
	{
		// Every finding, with the commit and file it is in
		std::vector<located> all;
		size_t files = 0;
		for (const auto& r : reviews)
		{
			files += r.result.files.size();
			for (const auto& f : r.result.files)
				for (const auto& s : f.report.signals) all.push_back({&r, &f, &s});
		}

		std::string out =
			std::format("# What the review finds in recent commits\n\n{}: {} repositories, {} commits, {} file changes "
		                "read in {:.1f} s.\n\n",
		                folder, repositories, reviews.size(), files, seconds);

		// By kind: how many at each level, and in how many commits
		struct tally
		{
			std::array<size_t, 3> levels{};
			std::unordered_set<const commit_review*> commits;
		};
		std::map<std::string_view, tally> by_kind;
		for (const auto& l : all)
		{
			auto& t = by_kind[kind_name(l.found->kind)];
			++t.levels[static_cast<size_t>(l.found->severity)];
			t.commits.insert(l.commit);
		}
		std::vector<std::pair<std::string_view, const tally*>> kinds;
		for (const auto& [kind, t] : by_kind) kinds.emplace_back(kind, &t);
		std::ranges::sort(kinds, [](const auto& a, const auto& b)
		{
			const auto weight = [](const tally& t)
			{
				return t.levels[2] * 1000000 + t.levels[1] * 1000 + t.levels[0];
			};
			return weight(*a.second) > weight(*b.second);
		});
		out += "| Signal | Warnings | Cautions | Info | Commits |\n|---|---|---|---|---|\n";
		for (const auto& [kind, t] : kinds)
			out += std::format("| `{}` | {} | {} | {} | {} |\n", kind, t->levels[2], t->levels[1], t->levels[0],
			                   t->commits.size());

		// Every warning but complexity's, commit by commit: complexity has a list of its own, the worst first
		constexpr size_t max_warnings = 400;
		out += "\n## Warnings\n";
		const auto is_complexity = [](const located& l)
		{
			return l.found->kind == signal_kind::complex_function || l.found->kind == signal_kind::complexity_up;
		};
		const auto listed_warning = [&](const located& l)
		{
			return l.found->severity == level::warning && !is_complexity(l);
		};
		size_t shown = 0;
		const commit_review* last = nullptr;
		for (const auto& l : all)
		{
			if (!listed_warning(l)) continue;
			if (++shown > max_warnings)
			{
				out += std::format("\n...and {} more\n", std::ranges::count_if(all, listed_warning) - max_warnings);
				break;
			}
			if (l.commit != last)
			{
				last = l.commit;
				out += std::format("\n- **{}** `{}` {} {} ({})\n", l.commit->repository, short_hash(l.commit->hash),
				                   code::format_day(l.commit->day), one_line(l.commit->subject, 100), l.commit->author);
			}
			out += std::format("  - {}\n", describe(l));
		}
		if (shown == 0) out += "\nNone.\n";

		// The most complex functions the commits wrote or made more complex, by their complexity after
		constexpr size_t max_complex = 30;
		std::vector<std::pair<int, const located*>> complex;
		for (const auto& l : all)
		{
			if (l.found->severity != level::warning || !is_complexity(l)) continue;
			const auto& fns = l.file->report.functions;
			const auto fn = std::ranges::find_if(fns, [&](const function_change& f)
			{ return f.line == l.found->line && f.name == l.found->symbol; });
			complex.emplace_back(fn == fns.end() ? 0 : fn->new_complexity, &l);
		}
		std::ranges::stable_sort(complex, std::greater{}, &std::pair<int, const located*>::first);
		out += std::format("\n## The most complex functions written ({} over twice the limit)\n\n", complex.size());
		for (size_t i = 0; i < complex.size() && i < max_complex; ++i)
		{
			const auto& l = *complex[i].second;
			out += std::format("- **{}** `{}` {}\n", l.commit->repository, short_hash(l.commit->hash), describe(l));
		}
		if (complex.empty()) out += "None.\n";

		// A few cautions of each kind, the first of each repository's before a second of any
		constexpr size_t per_kind = 8;
		out += "\n## Cautions, a few of each kind\n";
		for (const auto& [kind, t] : kinds)
		{
			if (t->levels[1] == 0) continue;
			out += std::format("\n### `{}` ({})\n\n", kind, t->levels[1]);
			std::unordered_set<std::string_view> repos_seen;
			std::unordered_set<const signal*> listed;
			for (const auto pass : {0, 1})
				for (const auto& l : all)
				{
					if (listed.size() == per_kind) break;
					if (l.found->severity != level::caution || kind_name(l.found->kind) != kind ||
					    listed.contains(l.found))
						continue;
					if (pass == 0 && !repos_seen.insert(l.commit->repository).second) continue;
					listed.insert(l.found);
					out += std::format("- **{}** `{}` {}\n", l.commit->repository, short_hash(l.commit->hash),
					                   describe(l));
				}
		}
		return out;
	}

	std::string audit_json_lines(const std::span<const commit_review> reviews)
	{
		std::string out;
		for (const auto& r : reviews)
			for (const auto& f : r.result.files)
				for (const auto& s : f.report.signals)
				{
					core::json::writer json;
					json.object()
						.text("repository", r.repository)
						.text("commit", r.hash)
						.text("day", code::format_day(r.day))
						.text("author", r.author)
						.text("subject", r.subject)
						.text("path", f.rel_path)
						.integer("line", s.line + 1)
						.text("kind", kind_name(s.kind))
						.text("severity", level_name(s.severity))
						.text("symbol", s.symbol)
						.text("message", s.message)
						.text("evidence", s.evidence)
						.end_object();
					out += json.str();
					out += '\n';
				}
		return out;
	}
}
