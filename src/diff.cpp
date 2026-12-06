// diff.cpp — Myers' line diff, and the rows that show two versions of a text side by side

#include "pch.h"
#include "diff.h"

namespace diff
{
	namespace
	{
		enum class op : uint8_t
		{
			keep,
			remove,
			add,
		};

		uint64_t hash_line(const std::string_view line)
		{
			uint64_t h = 1469598103934665603ull;
			for (const auto c : line) h = (h ^ static_cast<uint8_t>(c)) * 1099511628211ull;
			return h;
		}

		// The edit script turning a into b, an op for each line kept, removed or added, by Myers' greedy algorithm:
		// false where it takes more than max_edits. Every step's furthest reaches are kept to walk back from the end.
		bool myers(const std::span<const std::string> a, const std::span<const std::string> b, const int max_edits,
		           std::vector<op>& script)
		{
			const auto n = static_cast<int>(a.size());
			const auto m = static_cast<int>(b.size());
			std::vector<uint64_t> ha(a.size());
			std::vector<uint64_t> hb(b.size());
			std::ranges::transform(a, ha.begin(), hash_line);
			std::ranges::transform(b, hb.begin(), hash_line);
			const auto equal = [&](const int x, const int y)
			{
				return ha[x] == hb[y] && a[x] == b[y];
			};

			const auto limit = std::min(n + m, max_edits);
			const auto offset = limit + 1;
			std::vector<int> v(static_cast<size_t>(2 * limit + 3), 0);
			std::vector<std::vector<int>> trace;

			for (auto d = 0; d <= limit; ++d)
			{
				for (auto k = -d; k <= d; k += 2)
				{
					auto x = k == -d || (k != d && v[offset + k - 1] < v[offset + k + 1]) ? v[offset + k + 1]
					                                                                      : v[offset + k - 1] + 1;
					auto y = x - k;
					while (x < n && y < m && equal(x, y))
					{
						++x;
						++y;
					}
					v[offset + k] = x;
					if (x < n || y < m) continue;

					// Walk back from the end, step by step, to where each step began
					trace.emplace_back(v.begin() + offset - d, v.begin() + offset + d + 1);
					script.clear();
					x = n;
					y = m;
					for (auto step = d; step > 0; --step)
					{
						const auto& before = trace[static_cast<size_t>(step - 1)];
						const auto reach = [&](const int kk)
						{
							return before[static_cast<size_t>(kk + step - 1)];
						};
						const auto here = x - y;
						const auto from = here == -step || (here != step && reach(here - 1) < reach(here + 1))
						                      ? here + 1
						                      : here - 1;
						const auto from_x = reach(from);
						const auto from_y = from_x - from;
						while (x > from_x && y > from_y)
						{
							script.push_back(op::keep);
							--x;
							--y;
						}
						if (x == from_x)
						{
							script.push_back(op::add);
							--y;
						}
						else
						{
							script.push_back(op::remove);
							--x;
						}
					}
					while (x > 0 && y > 0)
					{
						script.push_back(op::keep);
						--x;
						--y;
					}
					std::ranges::reverse(script);
					return true;
				}
				trace.emplace_back(v.begin() + offset - d, v.begin() + offset + d + 1);
			}
			return false;
		}

		bool is_continuation(const char c)
		{
			return (static_cast<unsigned char>(c) & 0xC0) == 0x80;
		}
	}

	std::vector<row> side_by_side(const std::span<const std::string> left, const std::span<const std::string> right,
	                              const int max_edits)
	{
		std::vector<row> rows;
		const auto n = left.size();
		const auto m = right.size();

		// What both keep at the start and at the end costs the algorithm nothing
		size_t prefix = 0;
		while (prefix < n && prefix < m && left[prefix] == right[prefix]) ++prefix;
		size_t suffix = 0;
		while (suffix < n - prefix && suffix < m - prefix && left[n - 1 - suffix] == right[m - 1 - suffix]) ++suffix;

		rows.reserve(std::max(n, m));
		for (size_t i = 0; i < prefix; ++i) rows.push_back({static_cast<int>(i), static_cast<int>(i), row_kind::same});

		const auto a = left.subspan(prefix, n - prefix - suffix);
		const auto b = right.subspan(prefix, m - prefix - suffix);
		std::vector<op> script;
		if (!myers(a, b, max_edits, script))
		{
			// Too different to be worth aligning: all of one replaced by all of the other
			script.assign(a.size(), op::remove);
			script.insert(script.end(), b.size(), op::add);
		}

		// A run of removals and additions is shown a row at a time, the lines replaced across from their replacements
		std::vector<int> removed;
		std::vector<int> added;
		const auto flush = [&]
		{
			const auto count = std::max(removed.size(), added.size());
			for (size_t i = 0; i < count; ++i)
			{
				const auto l = i < removed.size() ? removed[i] : -1;
				const auto r = i < added.size() ? added[i] : -1;
				rows.push_back({l, r,
				                l >= 0 && r >= 0 ? row_kind::changed
				                : l >= 0         ? row_kind::removed
				                                 : row_kind::added});
			}
			removed.clear();
			added.clear();
		};

		auto x = static_cast<int>(prefix);
		auto y = static_cast<int>(prefix);
		for (const auto o : script)
		{
			if (o == op::keep)
			{
				flush();
				rows.push_back({x++, y++, row_kind::same});
			}
			else if (o == op::remove) removed.push_back(x++);
			else added.push_back(y++);
		}
		flush();

		for (size_t i = 0; i < suffix; ++i) rows.push_back({x++, y++, row_kind::same});
		return rows;
	}

	shared_ends common_ends(const std::string_view a, const std::string_view b)
	{
		const auto shortest = std::min(a.size(), b.size());
		size_t prefix = 0;
		while (prefix < shortest && a[prefix] == b[prefix]) ++prefix;
		while (prefix > 0 && prefix < a.size() && is_continuation(a[prefix])) --prefix;

		size_t suffix = 0;
		while (suffix < shortest - prefix && a[a.size() - 1 - suffix] == b[b.size() - 1 - suffix]) ++suffix;
		while (suffix > 0 && is_continuation(a[a.size() - suffix])) --suffix;
		return {static_cast<int>(prefix), static_cast<int>(suffix)};
	}

	std::vector<int> change_starts(const std::span<const row> rows)
	{
		std::vector<int> starts;
		for (size_t i = 0; i < rows.size(); ++i)
			if (rows[i].kind != row_kind::same && (i == 0 || rows[i - 1].kind == row_kind::same))
				starts.push_back(static_cast<int>(i));
		return starts;
	}
}
