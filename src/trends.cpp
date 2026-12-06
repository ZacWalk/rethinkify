// trends.cpp — Code-quality trends over bounded git history, each changed file's old and new text read through one
// read-only `git cat-file --batch` and measured with the declaration parser's Cognitive Complexity.

#include "pch.h"
#include "trends.h"
#include "cpp_index.h"
#include "workspace.h"

namespace trends
{
	namespace
	{
		// Lines removed within this many days of being added are early churn
		constexpr uint32_t early_churn_days = 21;
		// A Windows pipe's whole buffer, so one read takes all git has written so far
		constexpr size_t batch_buffer_bytes = 64 * 1024;
		// A commit's text, read for its first parent's name; a larger one leaves the parent for git to find
		constexpr uint64_t max_commit_bytes = 1024 * 1024;
		// Aliases kept: a few commits and their parents, enough for one commit's files read old and new in turn
		constexpr size_t max_aliases = 8;

		// Lower-case hex shorter than a full SHA-1 name, as the history keeps commit hashes
		bool is_abbreviation(const std::string_view rev)
		{
			return rev.size() >= 4 && rev.size() < 40 && std::ranges::all_of(rev, [](const char c) {
				return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
			});
		}

		// The full name of a commit's first parent, from its text's header; empty for a root commit
		std::string_view first_parent(const std::string_view commit)
		{
			const auto header = commit.substr(0, commit.find("\n\n"));
			const auto at = header.find("\nparent ");
			if (at == std::string_view::npos) return {};
			const auto name = header.substr(at + 8);
			return name.substr(0, name.find('\n'));
		}

		uint32_t monday_of(const uint32_t day)
		{
			return day - day % 7;
		}

		// Every week from first to last, both Mondays, with nothing counted yet
		std::vector<week> weeks_between(const uint32_t first, const uint32_t last)
		{
			std::vector<week> weeks((last - first) / 7 + 1);
			for (size_t i = 0; i < weeks.size(); ++i) weeks[i].first_day = first + static_cast<uint32_t>(i * 7);
			return weeks;
		}

		bool is_test_path(const std::string_view path)
		{
			const auto slash = path.rfind('/');
			const auto name = slash == std::string_view::npos ? path : path.substr(slash + 1);
			const auto holds = [](const std::string_view text, const std::string_view part)
			{
				return core::ifind(text, part) != std::string_view::npos;
			};
			// A test folder at the repository's top has no '/' before it
			const auto top = [path](const std::string_view folder)
			{
				return path.size() > folder.size() && core::icmp(path.substr(0, folder.size()), folder) == 0;
			};
			return holds(name, "test") || holds(path, "/tests/") || holds(path, "/test/") || top("tests/") ||
			       top("test/") || holds(name, "_spec.") || holds(name, ".spec.");
		}

		struct function_info
		{
			std::string_view scope;
			std::string_view name;
			uint32_t occurrence = 0; // among the text's functions of this scope and name, in source order
			int complexity = 0;
			int lines = 0;
		};

		// The functions one text defines, ordered by scope, name and occurrence. It is never moved once parsed: the
		// views point into names, whose short text a move would leave behind.
		struct parsed_text
		{
			cpp::name_table names;
			std::vector<function_info> functions;
		};

		bool same_function_less(const function_info& l, const function_info& r)
		{
			if (const auto c = l.scope.compare(r.scope); c != 0) return c < 0;
			return l.name < r.name;
		}

		bool function_less(const function_info& l, const function_info& r)
		{
			if (const auto c = l.scope.compare(r.scope); c != 0) return c < 0;
			if (const auto c = l.name.compare(r.name); c != 0) return c < 0;
			return l.occurrence < r.occurrence;
		}

		void parse_functions(const std::string_view text, const code::source_lang lang, parsed_text& out)
		{
			out.names = cpp::name_table{};
			out.functions.clear();
			if (text.empty()) return;

			for (const auto& s : cpp::parse_declarations(text, 0, out.names, nullptr, nullptr, lang))
			{
				if (s.kind != cpp::symbol_kind::function || (s.flags & cpp::symbol_flag::definition) == 0) continue;
				out.functions.push_back({out.names.text(s.scope), out.names.text(s.name), 0, s.complexity,
				                         static_cast<int>(s.end_line - s.line) + 1});
			}

			// Stable, so overloads are numbered in the order the text defines them
			std::ranges::stable_sort(out.functions, same_function_less);
			for (size_t i = 1; i < out.functions.size(); ++i)
			{
				const auto& before = out.functions[i - 1];
				auto& f = out.functions[i];
				if (f.scope == before.scope && f.name == before.name) f.occurrence = before.occurrence + 1;
			}
		}

		struct duplicate_scratch
		{
			std::vector<uint64_t> lines;
			std::unordered_set<uint64_t> windows;
		};

		// Repeated normalised 4-line windows, as Explore's find_duplicate_blocks_impl counts them in a file on disk:
		// short, brace, comment, include and import lines are skipped and spaces do not count
		uint32_t count_duplicate_blocks(const std::string_view text, duplicate_scratch& scratch)
		{
			if (text.size() < 256) return 0;

			auto& lines = scratch.lines;
			lines.clear();
			size_t pos = 0;
			while (pos < text.size())
			{
				auto end = text.find('\n', pos);
				if (end == std::string_view::npos) end = text.size();
				auto line = text.substr(pos, end - pos);
				pos = end + 1;

				while (!line.empty() && (line.front() == ' ' || line.front() == '\t' || line.front() == '\r'))
					line.remove_prefix(1);
				while (!line.empty() && (line.back() == ' ' || line.back() == '\t' || line.back() == '\r'))
					line.remove_suffix(1);
				if (line.size() < 18 || line.starts_with("//") || line.starts_with("/*") || line.starts_with("*") ||
				    line.starts_with("#include") || line.starts_with("using ") || line.starts_with("import "))
					continue;

				uint64_t hash = 14695981039346656037ULL;
				for (const auto c : line)
				{
					if (c == ' ' || c == '\t') continue;
					hash ^= static_cast<uint8_t>(c);
					hash *= 1099511628211ULL;
				}
				lines.push_back(hash);
			}
			if (lines.size() < 8) return 0;

			auto& seen = scratch.windows;
			seen.clear();
			seen.reserve(lines.size());
			uint32_t duplicates = 0;
			size_t i = 0;
			while (i + 4 <= lines.size())
			{
				uint64_t hash = 14695981039346656037ULL;
				for (size_t k = 0; k < 4; ++k)
				{
					hash ^= lines[i + k];
					hash *= 1099511628211ULL;
				}
				// Past the whole window after a repeat, so one longer copy is not counted at every line
				if (seen.insert(hash).second) ++i;
				else
				{
					++duplicates;
					i += 4;
				}
			}
			return duplicates;
		}

		// What each language's tests assert with, found in the text as written
		constexpr std::string_view cpp_asserts[] = {"ASSERT_", "EXPECT_", "REQUIRE(", "CHECK(", "assert(", "should::"};
		constexpr std::string_view rust_asserts[] = {"assert!", "assert_eq!", "assert_ne!"};
		constexpr std::string_view csharp_asserts[] = {"Assert."};
		constexpr std::string_view script_asserts[] = {"expect(", "assert.", "assert("};
		constexpr std::string_view python_asserts[] = {"assert ", "self.assert"};

		std::span<const std::string_view> assertion_tokens(const code::source_lang lang)
		{
			switch (lang)
			{
			case code::source_lang::cpp: return cpp_asserts;
			case code::source_lang::rust: return rust_asserts;
			case code::source_lang::csharp: return csharp_asserts;
			case code::source_lang::typescript: return script_asserts;
			case code::source_lang::python: return python_asserts;
			default: return {};
			}
		}

		int count_assertions(const std::string_view text, const code::source_lang lang)
		{
			auto count = 0;
			for (const auto token : assertion_tokens(lang))
				for (auto at = text.find(token); at != std::string_view::npos; at = text.find(token, at + token.size()))
					++count;
			return count;
		}

		// What a commit's changed files did to its week, with the buffers kept from one file to the next
		class change_analyser
		{
		public:
			explicit change_analyser(const limits& lim) : _lim(lim) {}

			// Commits come newest first, so the first change seen of a function in a week is how it ends the week
			void start_week() { _settled.clear(); }

			void file(week& w, const uint32_t path_id, const std::string_view path, const code::source_lang lang,
			          const std::string_view before, const std::string_view after)
			{
				parse_functions(before, lang, _before);
				parse_functions(after, lang, _after);
				const auto& old_functions = _before.functions;
				const auto& new_functions = _after.functions;
				size_t i = 0;
				size_t j = 0;
				while (i < old_functions.size() || j < new_functions.size())
				{
					if (j == new_functions.size() ||
					    (i < old_functions.size() && function_less(old_functions[i], new_functions[j])))
					{
						const auto& gone = old_functions[i++];
						w.complexity_removed += gone.complexity;
						settle(w, path_id, gone, false);
					}
					else if (i == old_functions.size() || function_less(new_functions[j], old_functions[i]))
					{
						const auto& added = new_functions[j++];
						w.complexity_added += added.complexity;
						settle(w, path_id, added, true);
					}
					else
					{
						const auto& was = old_functions[i++];
						const auto& now = new_functions[j++];
						if (now.complexity > was.complexity) w.complexity_added += now.complexity - was.complexity;
						else w.complexity_removed += was.complexity - now.complexity;
						if (now.complexity != was.complexity || now.lines != was.lines) settle(w, path_id, now, true);
					}
				}

				const auto duplicates_before = count_duplicate_blocks(before, _duplicates);
				const auto duplicates_after = count_duplicate_blocks(after, _duplicates);
				if (duplicates_after > duplicates_before) w.duplicate_blocks += duplicates_after - duplicates_before;

				if (is_test_path(path))
				{
					const auto change = count_assertions(after, lang) - count_assertions(before, lang);
					if (change > 0) w.assertions_added += change;
					else w.assertions_removed -= change;
				}
			}

		private:
			void settle(week& w, const uint32_t path_id, const function_info& f, const bool exists)
			{
				// A function removed later in the week is settled too, so an earlier change to it is not counted
				if (!_settled.insert(std::format("{}\n{}\n{}\n{}", path_id, f.scope, f.name, f.occurrence)).second ||
				    !exists)
					return;
				if (f.complexity > _lim.complexity) ++w.complex_functions;
				if (f.lines > _lim.function_lines) ++w.long_functions;
			}

			const limits& _lim;
			parsed_text _before;
			parsed_text _after;
			duplicate_scratch _duplicates;
			std::unordered_set<std::string> _settled;
		};

		void add(week& into, const week& w)
		{
			into.commits += w.commits;
			into.files += w.files;
			into.added += w.added;
			into.removed += w.removed;
			into.complexity_added += w.complexity_added;
			into.complexity_removed += w.complexity_removed;
			into.complex_functions += w.complex_functions;
			into.long_functions += w.long_functions;
			into.duplicate_blocks += w.duplicate_blocks;
			into.assertions_added += w.assertions_added;
			into.assertions_removed += w.assertions_removed;
			into.test_files += w.test_files;
			into.early_churn += w.early_churn;
		}
	}

	std::vector<std::string> batch_arguments(const core::file_path& repo)
	{
		std::vector<std::string> args{"--no-optional-locks", "-c", "core.fsmonitor=false", "-c",
		                              "core.quotePath=false"};
		if (git::on_windows_drive(repo.str()))
		{
			args.emplace_back("-c");
			args.emplace_back("core.autocrlf=true");
		}
		args.emplace_back("cat-file");
		args.emplace_back("--batch");
		return args;
	}

	std::optional<batch_header> parse_batch_header(const std::string_view line)
	{
		batch_header header;
		for (const auto answer : {std::string_view(" missing"), std::string_view(" ambiguous")})
		{
			if (line.ends_with(answer))
			{
				header.object = line.substr(0, line.size() - answer.size());
				header.missing = true;
				return header;
			}
		}

		const auto first = line.find(' ');
		const auto second = first == std::string_view::npos ? first : line.find(' ', first + 1);
		if (first == 0 || second == std::string_view::npos || line.find(' ', second + 1) != std::string_view::npos)
			return std::nullopt;

		const auto type = line.substr(first + 1, second - first - 1);
		if (type != "blob" && type != "tree" && type != "commit" && type != "tag") return std::nullopt;

		const auto size = line.substr(second + 1);
		const auto [end, error] = std::from_chars(size.data(), size.data() + size.size(), header.size);
		if (size.empty() || error != std::errc{} || end != size.data() + size.size()) return std::nullopt;

		header.object = line.substr(0, first);
		header.type = type;
		return header;
	}

	std::unique_ptr<batch_process> batch_process::start(const core::file_path& git, const core::file_path& repo)
	{
		if (git.is_empty() || repo.is_empty()) return nullptr;

		platform::process_options options;
		options.exe = git.str();
		options.cwd = repo.str();
		options.args = batch_arguments(repo);
		// A partial clone would otherwise fetch an object it lacks from its remote and write it into the repository
		options.env.emplace_back("GIT_NO_LAZY_FETCH=1");
		auto process = platform::process_spawn(options);
		if (!process) return nullptr;

		std::unique_ptr<batch_process> batch(new batch_process());
		batch->_process = std::move(process);
		batch->_buffer.resize(batch_buffer_bytes);
		return batch;
	}

	batch_process::~batch_process()
	{
		// With its input closed git ends by itself; terminating covers one still writing an answer nobody reads
		platform::process_close_input(_process);
		platform::process_terminate(_process);
	}

	std::optional<std::string> batch_process::read(const std::string_view rev, const std::string_view path,
	                                               const uint64_t max_bytes)
	{
		// A newline would make two requests of one, and every answer after it would be taken for the wrong one
		if (_failed || rev.empty() || rev.contains('\n') || path.contains('\n')) return std::nullopt;

		const auto name = name_of(rev);
		if (!name) return std::nullopt;

		batch_header header;
		std::string text;
		if (!ask(std::format("{}:{}", *name, path), max_bytes, header, text) || header.missing ||
		    header.type != "blob" || header.size > max_bytes)
			return std::nullopt;
		return text;
	}

	std::optional<std::string> batch_process::name_of(const std::string_view rev)
	{
		const auto commit = rev.ends_with('^') ? rev.substr(0, rev.size() - 1) : rev;
		if (!is_abbreviation(commit)) return std::string(rev);

		auto found = std::ranges::find(_aliases, rev, &alias::rev);
		if (found == _aliases.end())
		{
			// The commit's text gives the full names of it and its first parent both, for one request
			batch_header header;
			std::string text;
			if (!ask(commit, max_commit_bytes, header, text)) return std::nullopt;

			std::string own(commit);
			auto parent = own + '^';
			auto parent_name = header.missing ? std::string{} : parent;
			if (header.type == "commit" && header.size <= max_commit_bytes) parent_name = first_parent(text);
			_aliases.push_back({std::move(own), header.missing ? std::string{} : header.object});
			_aliases.push_back({std::move(parent), std::move(parent_name)});
			if (_aliases.size() > max_aliases) _aliases.erase(_aliases.begin(), _aliases.begin() + 2);
			found = std::ranges::find(_aliases, rev, &alias::rev);
		}
		if (found->name.empty()) return std::nullopt;
		return found->name;
	}

	bool batch_process::ask(const std::string_view object, const uint64_t max_bytes, batch_header& header,
	                        std::string& text)
	{
		const auto fail = [this]
		{
			_failed = true;
			return false;
		};

		std::string line(object);
		line += '\n';
		if (!platform::process_write(_process, line) || !read_line(line)) return fail();
		auto answer = parse_batch_header(line);
		if (!answer) return fail();
		header = std::move(*answer);
		if (header.missing) return true;

		// Too large, the object is still read to its end, or its bytes would be taken for the next answer's
		if (!receive(header.size, header.size <= max_bytes ? &text : nullptr)) return fail();
		if (_begin == _end && !fill()) return fail();
		if (_buffer[_begin++] != '\n') return fail();
		return true;
	}

	bool batch_process::fill()
	{
		if (_begin > 0)
		{
			std::memmove(_buffer.data(), _buffer.data() + _begin, _end - _begin);
			_end -= _begin;
			_begin = 0;
		}
		if (_end == _buffer.size()) return false;

		const auto bytes = platform::process_read(_process, _buffer.data() + _end, _buffer.size() - _end);
		_end += bytes;
		return bytes > 0;
	}

	bool batch_process::read_line(std::string& line)
	{
		for (;;)
		{
			const auto* const first = _buffer.data() + _begin;
			const auto* const last = _buffer.data() + _end;
			if (const auto* const newline = std::find(first, last, '\n'); newline != last)
			{
				line.assign(first, newline);
				_begin += static_cast<size_t>(newline - first) + 1;
				return true;
			}
			// A line longer than the buffer is no header git writes
			if (!fill()) return false;
		}
	}

	bool batch_process::receive(uint64_t bytes, std::string* const text)
	{
		if (text) text->reserve(text->size() + static_cast<size_t>(bytes));
		while (bytes > 0)
		{
			if (_begin == _end && !fill()) return false;
			const auto taken = static_cast<size_t>(std::min<uint64_t>(bytes, _end - _begin));
			if (text) text->append(_buffer.data() + _begin, taken);
			_begin += taken;
			bytes -= taken;
		}
		return true;
	}

	model build(const git::repo_history& history, const object_reader& read, const limits& lim,
	            const std::function<bool()>& cancelled)
	{
		model result;
		const auto& commits = history.commits;
		if (commits.empty()) return result;

		// The newest commits the limits allow, in the weeks up to the newest commit's
		const auto newest_week = monday_of(commits.front().day);
		const auto weeks_back = lim.max_weeks > 0 ? (static_cast<uint64_t>(lim.max_weeks) - 1) * 7 : newest_week;
		const auto oldest_week = newest_week > weeks_back ? newest_week - static_cast<uint32_t>(weeks_back) : 0u;
		size_t window = 0;
		while (window < commits.size() && (lim.max_commits == 0 || window < lim.max_commits) &&
		       monday_of(commits[window].day) >= oldest_week)
			++window;
		result.truncated = window < commits.size();
		if (window == 0) return result;

		auto first_week = newest_week;
		auto last_week = newest_week;
		for (size_t ci = 0; ci < window; ++ci)
		{
			first_week = std::min(first_week, monday_of(commits[ci].day));
			last_week = std::max(last_week, monday_of(commits[ci].day));
		}
		result.weeks = weeks_between(first_week, last_week);
		const auto week_of = [&](const uint32_t day) -> week&
		{
			return result.weeks[(monday_of(day) - first_week) / 7];
		};

		// What git log counted, oldest first, so lines added can be matched with those removed in the weeks after
		struct added_lines
		{
			uint32_t day = 0;
			int64_t lines = 0;
		};
		std::vector<std::vector<added_lines>> recent(history.paths.size());
		for (auto ci = window; ci-- > 0;)
		{
			const auto& c = commits[ci];
			auto& w = week_of(c.day);
			++w.commits;
			w.files += c.touch_count;
			w.added += c.total_added;
			w.removed += c.total_removed;

			for (uint32_t ti = 0; ti < c.touch_count; ++ti)
			{
				const auto& t = history.touches[c.first_touch + ti];
				const auto& path = history.paths[t.path_id];
				if (code::language_of(path) == code::source_lang::none) continue;
				if (is_test_path(path)) ++w.test_files;

				auto& lines = recent[t.path_id];
				std::erase_if(lines, [&c](const added_lines& a) { return a.day + early_churn_days < c.day; });
				// The newest lines first: what was written last is what is most often rewritten
				for (auto removed = static_cast<int64_t>(t.removed); removed > 0 && !lines.empty();)
				{
					auto& last = lines.back();
					const auto taken = std::min(removed, last.lines);
					w.early_churn += taken;
					removed -= taken;
					last.lines -= taken;
					if (last.lines == 0) lines.pop_back();
				}
				if (t.added > 0) lines.push_back({c.day, t.added});
			}
		}

		change_analyser analyser(lim);
		auto analysed_week = UINT32_MAX;
		std::string parent;
		const auto fits = [&lim](const std::optional<std::string>& text)
		{
			return text && (lim.max_file_bytes == 0 || text->size() <= lim.max_file_bytes);
		};

		for (size_t ci = 0; ci < window; ++ci)
		{
			if (cancelled && cancelled())
			{
				result.weeks.clear();
				result.error = "cancelled";
				return result;
			}

			const auto& c = commits[ci];
			auto& w = week_of(c.day);
			if (monday_of(c.day) != analysed_week)
			{
				analysed_week = monday_of(c.day);
				analyser.start_week();
			}
			parent = c.hash;
			parent += '^';

			uint32_t files = 0;
			for (uint32_t ti = 0; ti < c.touch_count && read && !c.hash.empty(); ++ti)
			{
				const auto& t = history.touches[c.first_touch + ti];
				const auto& path = history.paths[t.path_id];
				const auto lang = code::language_of(path);
				// A binary file's counts and a change of mode alone have no lines on either side
				if (lang == code::source_lang::none || (t.added == 0 && t.removed == 0)) continue;
				if (lim.max_files_per_commit > 0 && files == lim.max_files_per_commit) break;
				++files;

				// A side git does not give is the file's absence only where numstat counts no lines on it; otherwise
				// it is too large to read, and the file is passed over rather than taken as added or deleted
				const auto after = read(c.hash, path);
				const auto has_after = fits(after);
				if (has_after) ++result.files_read;
				if (!has_after && t.added > 0) continue;

				const auto before = read(parent, path);
				const auto has_before = fits(before);
				if (has_before) ++result.files_read;
				if (!has_before && (t.removed > 0 || !has_after)) continue;

				analyser.file(w, t.path_id, path, lang, has_before ? std::string_view(*before) : std::string_view{},
				              has_after ? std::string_view(*after) : std::string_view{});
			}
			++result.commits_analysed;
		}
		return result;
	}

	model build_from_git(const git::repo_history& history, const core::file_path& git, const limits& lim,
	                     const std::function<bool()>& cancelled)
	{
		if (history.commits.empty()) return {};

		const auto batch = batch_process::start(git, history.repo_path);
		if (!batch)
		{
			model failed;
			failed.error = "git did not start";
			return failed;
		}

		const auto max_bytes = lim.max_file_bytes > 0 ? lim.max_file_bytes : std::numeric_limits<uint64_t>::max();
		return build(history, [&batch, max_bytes](const std::string_view rev, const std::string_view path)
		{ return batch->read(rev, path, max_bytes); }, lim, cancelled);
	}

	model merge(const std::span<const model> models)
	{
		model result;
		auto first_week = UINT32_MAX;
		auto last_week = 0u;
		auto failed = !models.empty();
		for (const auto& m : models)
		{
			result.commits_analysed += m.commits_analysed;
			result.files_read += m.files_read;
			result.truncated = result.truncated || m.truncated;
			if (m.error.empty()) failed = false;
			for (const auto& w : m.weeks)
			{
				first_week = std::min(first_week, w.first_day);
				last_week = std::max(last_week, w.first_day);
			}
		}
		// One repository git could not read leaves the others' trends to show
		if (failed) result.error = models.front().error;
		if (first_week > last_week) return result;

		result.weeks = weeks_between(first_week, last_week);
		for (const auto& m : models)
			for (const auto& w : m.weeks) add(result.weeks[(w.first_day - first_week) / 7], w);
		return result;
	}
}
