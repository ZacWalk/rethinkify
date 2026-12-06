// review_model.cpp — What the review makes of a change: each changed file analysed, the dependencies manifests gain,
// the queue ordered so what needs eyes comes first, and the prompt that hands notes and findings back to the agent

#include "pch.h"

#include "review_model.h"

namespace review
{
	std::string_view group_name(const group g)
	{
		switch (g)
		{
		case group::needs_eyes: return "Needs eyes";
		case group::skim: return "Skim";
		case group::reviewed: return "Reviewed";
		}
		return {};
	}

	std::string path_key(const std::string_view path)
	{
		std::string key(path);
		std::ranges::replace(key, '\\', '/');
		return key;
	}

	uint64_t hash_text(const std::string_view text)
	{
		// FNV-1a: whether a file changed since it was marked, not a defence against anyone
		uint64_t h = 1469598103934665603ull;
		for (const auto c : text)
		{
			h ^= static_cast<uint8_t>(c);
			h *= 1099511628211ull;
		}
		return h;
	}

	bool is_test_path(const std::string_view rel_path)
	{
		const auto slash = rel_path.find_last_of('/');
		const auto name = slash == std::string_view::npos ? rel_path : rel_path.substr(slash + 1);
		const auto has = [](const std::string_view text, const std::string_view part)
		{
			return std::ranges::search(text, part, [](const char a, const char b) {
				return core::to_lower(a) == core::to_lower(b);
			}).begin() != text.end();
		};
		if (has(name, "test") || has(name, "_spec.") || has(name, ".spec.")) return true;
		const auto starts = [&](const std::string_view prefix)
		{
			return rel_path.size() >= prefix.size() && has(rel_path.substr(0, prefix.size()), prefix);
		};
		return has(rel_path, "/tests/") || has(rel_path, "/test/") || starts("tests/") || starts("test/");
	}

	bool is_binary(const std::string_view text)
	{
		return text.substr(0, std::min<size_t>(text.size(), 8000)).find('\0') != std::string_view::npos;
	}

	void finish_entry(file_entry& e)
	{
		e.warnings = 0;
		e.cautions = 0;
		e.worst = level::info;
		for (const auto& s : e.report.signals)
		{
			if (s.severity == level::warning) ++e.warnings;
			else if (s.severity == level::caution) ++e.cautions;
			e.worst = std::max(e.worst, s.severity);
		}
		// What needs eyes first: what the review found, then complexity added, then how much changed; code before
		// what is not, and a test's change ahead of a skim since a weakened test hides the rest
		const auto changed = e.report.added_lines + e.report.removed_lines;
		e.priority = e.warnings * 1000 + e.cautions * 300 + std::max(0, e.report.complexity_delta) * 30 +
		             std::min(300, changed / 4) + (e.is_code ? 50 : 0) + (e.is_test && changed > 0 ? 20 : 0);
	}

	const file_entry* model::find(const core::file_path& path) const
	{
		const auto it = by_path.find(path_key(path.str()));
		return it == by_path.end() ? nullptr : &files[it->second];
	}

	void model::finish()
	{
		std::ranges::stable_sort(files, [](const file_entry& a, const file_entry& b)
		{
			if (a.priority != b.priority) return a.priority > b.priority;
			return a.rel_path < b.rel_path;
		});
		added = removed = complexity_delta = warnings = cautions = 0;
		by_path.clear();
		for (size_t i = 0; i < files.size(); ++i)
		{
			const auto& f = files[i];
			added += f.report.added_lines;
			removed += f.report.removed_lines;
			complexity_delta += f.report.complexity_delta;
			warnings += f.warnings;
			cautions += f.cautions;
			by_path.emplace(path_key(f.path.str()), i);
		}
	}

	std::string dependency_key(const deps::dependency& d)
	{
		return core::to_lower(std::format("{}:{}", deps::ecosystem_name(d.eco), d.name));
	}

	signal dependency_signal(const deps::dependency& d, const deps::verdict* v, const uint32_t today)
	{
		signal s;
		s.line = d.line;
		s.symbol = d.name;
		s.evidence = d.version.empty() ? d.name : std::format("{} {}", d.name, d.version);
		const auto where = deps::ecosystem_name(d.eco);
		if (v && v->checked && !v->exists)
		{
			s.kind = signal_kind::dependency_unverified;
			s.severity = level::warning;
			s.message = std::format("{} is not on {}: a name that may have been invented", d.name, where);
		}
		else if (v && v->checked && v->very_new(today))
		{
			s.kind = signal_kind::dependency_unverified;
			s.severity = level::warning;
			s.message = std::format("{} was first published on {} {} days ago", d.name, where, today - v->created_day);
		}
		else if (v && v->checked && v->little_used())
		{
			s.kind = signal_kind::dependency_unverified;
			s.severity = level::caution;
			s.message = std::format("{} is little used on {}: {} downloads", d.name, where, v->downloads);
		}
		else
		{
			s.kind = signal_kind::dependency_added;
			s.severity = level::info;
			s.message = v && v->checked ? std::format("adds {} from {}", s.evidence, where)
			            : deps::can_check_online(d.eco)
			                ? std::format("adds {} from {}, not checked online", s.evidence, where)
			                : std::format("adds {} ({})", s.evidence, where);
		}
		return s;
	}

	namespace
	{
		void sort_signals(std::vector<signal>& signals)
		{
			std::ranges::stable_sort(signals, [](const signal& a, const signal& b)
			{
				if (a.severity != b.severity) return a.severity > b.severity;
				return a.line < b.line;
			});
		}
	}

	void apply_verdicts(model& m, const std::function<const deps::verdict*(const deps::dependency&)>& verdict_of,
	                    const uint32_t today)
	{
		for (auto& f : m.files)
		{
			if (f.new_dependencies.empty()) continue;
			std::erase_if(f.report.signals, [](const signal& s)
			{ return s.kind == signal_kind::dependency_added || s.kind == signal_kind::dependency_unverified; });
			for (const auto& d : f.new_dependencies)
				f.report.signals.push_back(dependency_signal(d, verdict_of ? verdict_of(d) : nullptr, today));
			sort_signals(f.report.signals);
			finish_entry(f);
		}
		m.finish();
	}

	model analyse(const std::vector<candidate>& candidates, const change_context& ctx, const limits& lim)
	{
		model m;
		std::vector<file_input> inputs;
		std::vector<file_entry> entries;
		inputs.reserve(candidates.size());
		entries.reserve(candidates.size());
		for (const auto& c : candidates)
		{
			if (!c.too_large && !c.baseline && !c.current) continue;
			if (!c.too_large && c.baseline && c.current && *c.baseline == *c.current) continue;

			file_entry e;
			e.path = c.path;
			e.rel_path = c.rel_path;
			e.repo_name = c.repo_name;
			e.code = c.code;
			e.is_new = c.too_large ? c.code == 'A' || c.code == 'U' : !c.baseline;
			e.is_deleted = !c.too_large && !c.current;
			e.is_test = is_test_path(c.rel_path);
			e.is_code = code::language_of(c.rel_path) != code::source_lang::none;
			e.is_binary = c.too_large || (c.baseline && is_binary(*c.baseline)) || (c.current && is_binary(*c.current));
			e.text_hash = c.current ? hash_text(*c.current) : 0;

			file_input in;
			in.path = c.rel_path;
			in.is_new = e.is_new;
			in.is_deleted = e.is_deleted;
			in.is_test = e.is_test;
			if (!e.is_binary)
			{
				in.baseline = c.baseline ? std::string_view(*c.baseline) : std::string_view{};
				in.current = c.current ? std::string_view(*c.current) : std::string_view{};
			}
			in.is_vendored = code::is_generated_or_vendored(c.rel_path) ||
			                 looks_generated(in.is_deleted ? in.baseline : in.current);
			inputs.push_back(in);
			entries.push_back(std::move(e));
		}

		// Each file alone, then what needs the change as a whole: copies, tests that cover it, includes that resolve
		std::vector<file_report> reports;
		reports.reserve(inputs.size());
		for (size_t i = 0; i < inputs.size(); ++i)
			reports.push_back(entries[i].is_binary ? file_report{} : analyse_file(inputs[i], lim));
		std::vector<file_input> text_inputs;
		std::vector<file_report> text_reports;
		std::vector<size_t> text_index;
		for (size_t i = 0; i < inputs.size(); ++i)
		{
			if (entries[i].is_binary) continue;
			text_inputs.push_back(inputs[i]);
			text_reports.push_back(std::move(reports[i]));
			text_index.push_back(i);
		}
		analyse_change(text_inputs, text_reports, ctx, lim);
		for (size_t k = 0; k < text_index.size(); ++k) reports[text_index[k]] = std::move(text_reports[k]);

		const auto today = code::today_day();
		for (size_t i = 0; i < entries.size(); ++i)
		{
			auto& e = entries[i];
			e.report = std::move(reports[i]);
			const auto slash = e.rel_path.find_last_of('/');
			const auto name = slash == std::string::npos ? std::string_view(e.rel_path)
			                                             : std::string_view(e.rel_path).substr(slash + 1);
			if (!e.is_binary && deps::is_dependency_manifest(name))
			{
				e.new_dependencies = deps::added_dependencies(name, inputs[i].baseline, inputs[i].current);
				for (const auto& d : e.new_dependencies)
					e.report.signals.push_back(dependency_signal(d, nullptr, today));
				sort_signals(e.report.signals);
			}
			finish_entry(e);
		}
		m.files = std::move(entries);
		m.finish();
		return m;
	}

	std::string make_prompt(const std::span<const note> notes, const model& m, const std::string_view baseline,
	                        const std::function<bool(const file_entry&)>& reviewed)
	{
		std::string out;
		out += std::format("I reviewed the changes since {}. ", baseline);
		if (!notes.empty())
		{
			out += "Please address these review notes:\n\n";
			int n = 0;
			for (const auto& note : notes)
			{
				out += std::format("{}. {}", ++n, note.rel_path);
				if (note.line >= 0) out += std::format(":{}", note.line + 1);
				out += std::format(" - {}\n", note.text);
				auto context = std::string_view(note.context);
				while (!context.empty() && (context.front() == ' ' || context.front() == '\t'))
					context.remove_prefix(1);
				if (!context.empty()) out += std::format("   > {}\n", context.substr(0, 160));
			}
			out += "\n";
		}

		// What the review found in what is still to review, worst first; info is left to the reader
		std::vector<std::pair<const file_entry*, const signal*>> findings;
		for (const auto& f : m.files)
		{
			if (reviewed && reviewed(f)) continue;
			for (const auto& s : f.report.signals)
				if (s.severity != level::info) findings.emplace_back(&f, &s);
		}
		std::ranges::stable_sort(findings,
		                         [](const auto& a, const auto& b) { return a.second->severity > b.second->severity; });
		constexpr size_t max_findings = 60;
		if (!findings.empty())
		{
			out += notes.empty() ? "Please look at what an automated review found:\n\n"
			                     : "An automated review also found:\n\n";
			for (size_t i = 0; i < std::min(findings.size(), max_findings); ++i)
			{
				const auto& [f, s] = findings[i];
				out += std::format("- {}", f->rel_path);
				if (s->line >= 0) out += std::format(":{}", s->line + 1);
				out += std::format(" [{}] {}", kind_name(s->kind), s->message);
				if (!s->evidence.empty()) out += std::format(": `{}`", s->evidence);
				out += "\n";
			}
			if (findings.size() > max_findings) out += std::format("- and {} more\n", findings.size() - max_findings);
			out += "\n";
		}
		if (notes.empty() && findings.empty()) out += "Nothing needs changing.\n";
		else
			out += "Fix what is wrong rather than weakening tests or silencing errors, and say which of these you "
				   "changed and why.\n";
		return out;
	}
}
