// cpp_refs.cpp — Fast two-stage lexical reference search and implementation/test counterpart lookup.

#include "pch.h"
#include "cpp_refs.h"
#include "document.h"
#include "lang_parsers.h"

namespace cpp
{
	namespace
	{
		bool read_source_into(const core::file_path& path, std::string& buf)
		{
			const auto f = platform::open_file(path, platform::file_open_mode::read);
			if (!f) return false;
			const auto sz = f->size();
			if (sz == 0 || sz > max_reference_file_bytes) return false;
			buf.resize(sz);
			uint32_t got = 0;
			while (got < sz)
			{
				const auto n = f->read(reinterpret_cast<uint8_t*>(buf.data()) + got, sz - got);
				if (n == 0) break;
				got += static_cast<uint32_t>(n);
			}
			buf.resize(got);
			return !buf.empty();
		}

		// Returns enclosing function/class name for a 0-based line using sorted symbol ranges.
		std::string find_enclosing(const std::vector<std::pair<std::string, std::pair<uint32_t, uint32_t>>>& ranges,
		                           const uint32_t line)
		{
			std::string best;
			uint32_t best_span = std::numeric_limits<uint32_t>::max();
			for (const auto& [qname, span] : ranges)
			{
				if (span.first > line) break;
				if (line <= span.second && span.second > span.first)
				{
					const auto width = span.second - span.first;
					if (width <= best_span)
					{
						best_span = width;
						best = qname;
					}
				}
			}
			return best;
		}

		std::string_view line_slice_at(const std::string_view source, const uint32_t offset, uint32_t& line_start_out)
		{
			size_t start = std::min<size_t>(offset, source.size());
			while (start > 0 && source[start - 1] != '\n') --start;
			size_t end = std::min<size_t>(offset, source.size());
			while (end < source.size() && source[end] != '\n' && source[end] != '\r') ++end;
			line_start_out = static_cast<uint32_t>(start);
			return source.substr(start, end - start);
		}

		std::string strip_test_affixes(std::string_view stem)
		{
			auto lower = std::string(stem);
			std::ranges::transform(lower, lower.begin(),
			                       [](const unsigned char c) { return static_cast<char>(std::tolower(c)); });
			for (const std::string_view pre : {"test_", "tests_"})
				if (lower.starts_with(pre)) return lower.substr(pre.size());
			for (const std::string_view suf : {".tests", ".test", ".spec", "_tests", "_test", "tests", "test"})
				if (lower.size() > suf.size() && lower.ends_with(suf)) return lower.substr(0, lower.size() - suf.size());
			return lower;
		}

		bool looks_like_test_stem(std::string_view stem)
		{
			auto lower = std::string(stem);
			std::ranges::transform(lower, lower.begin(),
			                       [](const unsigned char c) { return static_cast<char>(std::tolower(c)); });
			return lower == "tests" || lower == "test" || lower.starts_with("test_") || lower.starts_with("tests_") ||
			       lower.ends_with("_test") || lower.ends_with("_tests") || lower.ends_with(".test") ||
			       lower.ends_with(".tests") || lower.ends_with(".spec") ||
			       (lower.size() > 5 && lower.ends_with("tests")) || (lower.size() > 4 && lower.ends_with("test"));
		}

		std::string_view stem_of(const std::string_view filename)
		{
			const auto dot = filename.rfind('.');
			return dot == std::string_view::npos ? filename : filename.substr(0, dot);
		}
	}

	void find_references_in_text(const std::string_view name, const core::file_path& path,
	                             const std::string_view source,
	                             const std::vector<std::pair<std::string, std::pair<uint32_t, uint32_t>>>& ranges,
	                             std::vector<reference_match>& out, const size_t max_results)
	{
		if (name.empty() || source.empty() || out.size() >= max_results) return;
		// Stage 1: raw byte substring pre-filter (rejects ~98% of files without lexing)
		if (source.find(name) == std::string_view::npos) return;

		// Stage 2: language-aware lexical scan skips each language's comments and string literals
		const auto lang = code::language_of(path.str());
		const auto eff_lang = lang == code::source_lang::none ? code::source_lang::cpp : lang;
		lang::scan_identifiers(eff_lang, source,
		                       [&](const std::string_view text, const uint32_t offset, const uint32_t line,
		                           const uint32_t column)
		{
			if (out.size() >= max_results || text != name) return;

			uint32_t line_start = 0;
			const auto raw_line = line_slice_at(source, offset, line_start);
			// Trim leading whitespace for crisp display, keeping exact match position inside snippet
			size_t lead = 0;
			while (lead < raw_line.size() && (raw_line[lead] == ' ' || raw_line[lead] == '\t')) ++lead;
			auto snippet = raw_line.substr(lead);
			int match_pos = static_cast<int>(column >= lead ? column - lead : 0);

			// Cap long/minified lines at 200 bytes around the match
			if (snippet.size() > 200)
			{
				const size_t win_start = match_pos > 60 ? static_cast<size_t>(match_pos - 60) : 0;
				const size_t win_len = std::min<size_t>(200, snippet.size() - win_start);
				snippet = snippet.substr(win_start, win_len);
				match_pos -= static_cast<int>(win_start);
			}

			reference_match m;
			m.file = path;
			m.enclosing_symbol = find_enclosing(ranges, line);
			m.line_text = std::string(snippet);
			m.line = static_cast<int>(line);
			m.column = static_cast<int>(column);
			m.length = static_cast<int>(name.size());
			m.line_match_pos = std::max(0, match_pos);
			out.push_back(std::move(m));
		});
	}

	reference_results find_references(const std::string_view name, std::vector<reference_file_input> files,
	                                  const std::shared_ptr<const cpp::index>& index_snapshot,
	                                  const idx::reverse_index_ptr& reverse_snapshot,
	                                  const std::atomic<uint64_t>* cancel_gen, const uint64_t expected_gen)
	{
		reference_results res;
		res.symbol_name = std::string(name);
		if (name.empty()) return res;

		// Reverse-index pruning: keep files in the exact identifier posting list, plus any open/unsaved
		// buffer or file not present in the immutable reverse-index snapshot (guaranteeing zero false negatives).
		if (reverse_snapshot && name.size() >= 2)
		{
			const auto hits = reverse_snapshot->files_with_ident(name);
			std::unordered_set<std::string, core::ihash, core::ieq> allowed;
			allowed.reserve(hits.size());
			for (const uint32_t fid : hits)
				if (fid < reverse_snapshot->files.size()) allowed.insert(reverse_snapshot->files[fid].str());

			std::erase_if(files, [&](const reference_file_input& f)
			{
				if (!f.open_text.empty()) return false;
				if (!reverse_snapshot->contains_file(f.path)) return false;
				return !allowed.contains(f.path.str());
			});
		}

		// Rank files so active file and same-repo/include-connected files appear first
		std::ranges::stable_sort(files, [](const reference_file_input& a, const reference_file_input& b)
		{ return a.rank < b.rank; });

		const auto hw = std::thread::hardware_concurrency();
		const size_t workers = files.size() < 64 ? 1u : std::clamp<size_t>(hw ? hw : 4u, 2u, 8u);

		if (workers == 1)
		{
			std::vector<std::pair<std::string, std::pair<uint32_t, uint32_t>>> ranges;
			std::string disk_buf;
			disk_buf.reserve(64 * 1024);
			for (const auto& entry : files)
			{
				if (cancel_gen && cancel_gen->load(std::memory_order_relaxed) != expected_gen) break;
				if (res.matches.size() >= max_reference_results)
				{
					res.limit_reached = true;
					break;
				}
				std::string_view src = entry.open_text;
				if (src.empty())
				{
					if (!read_source_into(entry.path, disk_buf)) continue;
					src = disk_buf;
				}
				if (src.find(name) == std::string_view::npos) continue;

				ranges.clear();
				if (index_snapshot)
				{
					if (const auto fid = index_snapshot->find_file(entry.path.str()); fid != 0)
					{
						for (const auto& s : index_snapshot->in_file(fid))
							if (s.end_line > s.line && s.kind != symbol_kind::name_space)
								ranges.emplace_back(index_snapshot->qualified_name(s), std::pair{s.line, s.end_line});
					}
				}
				find_references_in_text(name, entry.path, src, ranges, res.matches, max_reference_results);
			}
			if (res.matches.size() >= max_reference_results) res.limit_reached = true;
			return res;
		}

		// Parallel work-stealing scan across shards; preserves ranked file order when merging.
		struct file_hits
		{
			size_t file_index = 0;
			std::vector<reference_match> hits;
		};
		std::vector<std::vector<file_hits>> per_worker(workers);
		std::atomic<size_t> cursor{0};
		std::atomic<size_t> total_found{0};
		std::vector<std::thread> threads;
		threads.reserve(workers);

		for (size_t w = 0; w < workers; ++w)
		{
			threads.emplace_back([&, w]
			{
				std::string disk_buf;
				disk_buf.reserve(64 * 1024);
				std::vector<std::pair<std::string, std::pair<uint32_t, uint32_t>>> ranges;
				std::vector<reference_match> local;

				for (;;)
				{
					if (cancel_gen && cancel_gen->load(std::memory_order_relaxed) != expected_gen) break;
					if (total_found.load(std::memory_order_relaxed) >= max_reference_results) break;
					const size_t idx = cursor.fetch_add(1, std::memory_order_relaxed);
					if (idx >= files.size()) break;

					const auto& entry = files[idx];
					std::string_view src = entry.open_text;
					if (src.empty())
					{
						if (!read_source_into(entry.path, disk_buf)) continue;
						src = disk_buf;
					}
					if (src.find(name) == std::string_view::npos) continue;

					ranges.clear();
					if (index_snapshot)
					{
						if (const auto fid = index_snapshot->find_file(entry.path.str()); fid != 0)
						{
							for (const auto& s : index_snapshot->in_file(fid))
								if (s.end_line > s.line && s.kind != symbol_kind::name_space)
									ranges.emplace_back(index_snapshot->qualified_name(s),
									                    std::pair{s.line, s.end_line});
						}
					}

					local.clear();
					find_references_in_text(name, entry.path, src, ranges, local, max_reference_results);
					if (!local.empty())
					{
						total_found.fetch_add(local.size(), std::memory_order_relaxed);
						per_worker[w].push_back({idx, std::move(local)});
					}
				}
			});
		}
		for (auto& t : threads) t.join();

		std::vector<file_hits> all;
		for (auto& bucket : per_worker)
			for (auto& fh : bucket) all.push_back(std::move(fh));
		std::ranges::sort(all, [](const file_hits& a, const file_hits& b) { return a.file_index < b.file_index; });

		for (auto& fh : all)
		{
			for (auto& m : fh.hits)
			{
				res.matches.push_back(std::move(m));
				if (res.matches.size() >= max_reference_results)
				{
					res.limit_reached = true;
					return res;
				}
			}
		}
		return res;
	}

	reference_results find_references_fast(const std::string_view name, const idx::reverse_index_ptr& reverse_snapshot,
	                                       std::vector<reference_file_input> extra_open_files,
	                                       const core::file_path& active_path, const core::file_path& active_repo,
	                                       const std::shared_ptr<const cpp::index>& index_snapshot,
	                                       const std::atomic<uint64_t>* cancel_gen, const uint64_t expected_gen)
	{
		if (!reverse_snapshot || name.size() < 2)
			return find_references(name, std::move(extra_open_files), index_snapshot, nullptr, cancel_gen, expected_gen);

		std::unordered_set<std::string, core::ihash, core::ieq> seen;
		seen.reserve(extra_open_files.size() + 32);
		for (const auto& f : extra_open_files) seen.insert(f.path.str());

		const auto active_lang = code::language_of(active_path.str());
		const auto hits = reverse_snapshot->files_with_ident(name);
		extra_open_files.reserve(extra_open_files.size() + hits.size());
		for (const uint32_t fid : hits)
		{
			if (fid >= reverse_snapshot->files.size()) continue;
			const auto& p = reverse_snapshot->files[fid];
			if (!seen.insert(p.str()).second) continue;
			int rank = 3;
			if (p == active_path) rank = 0;
			else
			{
				const bool same_lang =
					active_lang != code::source_lang::none && code::language_of(p.str()) == active_lang;
				const bool same_repo = !active_repo.is_empty() && workspace::contains(active_repo, p);
				if (same_lang && same_repo) rank = 1;
				else if (same_lang || same_repo) rank = 2;
			}
			extra_open_files.push_back({p, {}, rank});
		}

		// Already pruned to exact posting hits + open buffers — skip redundant contains_file() pass!
		return find_references(name, std::move(extra_open_files), index_snapshot, nullptr, cancel_gen, expected_gen);
	}

	std::optional<core::file_path> find_test_counterpart(const core::file_path& current,
	                                                     const std::span<const core::file_path> all_files)
	{
		if (current.is_empty()) return std::nullopt;
		const auto cur_name = current.name().sv();
		const auto cur_stem = stem_of(cur_name);
		const bool is_test = looks_like_test_stem(cur_stem);
		const auto base = strip_test_affixes(cur_stem);
		if (base.empty()) return std::nullopt;

		const auto cur_folder = current.folder().text();
		int best_score = 0;
		core::file_path best;

		for (const auto& candidate : all_files)
		{
			if (candidate == current) continue;
			const auto cname = candidate.name().sv();
			const auto cstem = stem_of(cname);
			const bool cand_is_test = looks_like_test_stem(cstem);
			if (cand_is_test == is_test) continue;

			const auto cbase = strip_test_affixes(cstem);
			// Skip test-harness headers like `test.h` when looking for runnable test suites (unless exact stem match)
			if (!is_test && code::classify_file(cname) == code::category::cpp_header && cbase != base) continue;

			int score = 0;
			if (cbase == base) score += 100;
			else if (!is_test && (cstem == "tests" || cstem == "test")) score += 20;
			else if (cbase.contains(base) || base.contains(cbase)) score += 45;
			else continue;

			// Prefer same folder or same repository prefix
			const auto cfolder = candidate.folder().text();
			if (core::icmp(cfolder, cur_folder) == 0) score += 40;
			else
			{
				size_t common = 0;
				const auto limit = std::min(cfolder.size(), cur_folder.size());
				while (common < limit && std::tolower(static_cast<unsigned char>(cfolder[static_cast<uint32_t>(common)])) ==
				                             std::tolower(static_cast<unsigned char>(cur_folder[static_cast<uint32_t>(common)])))
					++common;
				score += static_cast<int>(std::min<size_t>(common / 2, 30));
			}

			if (score > best_score)
			{
				best_score = score;
				best = candidate;
			}
		}

		if (best_score > 0) return best;
		return std::nullopt;
	}
}
