// reverse_index.cpp — Contiguous VByte-compressed identifier and trigram reverse index.

#include "pch.h"
#include "reverse_index.h"

namespace idx
{
	namespace
	{
		inline void append_varint(std::vector<uint8_t>& out, uint32_t v)
		{
			while (v >= 0x80u)
			{
				out.push_back(static_cast<uint8_t>(v) | 0x80u);
				v >>= 7;
			}
			out.push_back(static_cast<uint8_t>(v));
		}

		inline uint32_t read_varint(const uint8_t* data, const size_t end, size_t& pos) noexcept
		{
			uint32_t v = 0;
			int shift = 0;
			while (pos < end)
			{
				const uint8_t b = data[pos++];
				v |= static_cast<uint32_t>(b & 0x7Fu) << shift;
				if ((b & 0x80u) == 0) break;
				shift += 7;
				if (shift >= 32) break;
			}
			return v;
		}

		inline bool is_trigram_byte(const uint8_t c) noexcept
		{
			return c >= 0x20u && c != 0x7Fu;
		}
	}

	void file_token_collector::reset()
	{
		if (++_stamp == 0)
		{
			_ident_stamps.fill(0);
			_tri_stamps.fill(0);
			_stamp = 1;
		}
		_idents.clear();
		_trigrams.clear();
		_ident_overflow = false;
		_tri_overflow = false;
	}

	void file_token_collector::add_ident(const std::string_view ident)
	{
		if (ident.size() < 2) return;
		const uint64_t h = hash_ident(ident);

		// Fast O(1) stamp-table dedup (open addressing with up to 4 probes before falling back to sort+unique)
		if (!_ident_overflow)
		{
			size_t slot = static_cast<size_t>(h) & (ident_slots - 1);
			for (int p = 0; p < 8; ++p)
			{
				if (_ident_stamps[slot] != _stamp)
				{
					_ident_stamps[slot] = _stamp;
					_ident_keys[slot] = h;
					_idents.push_back(h);
					return;
				}
				if (_ident_keys[slot] == h) return;
				slot = (slot + 1) & (ident_slots - 1);
			}
			_ident_overflow = true;
		}
		_idents.push_back(h);
	}

	void file_token_collector::extract_trigrams(const std::string_view text)
	{
		if (text.size() < 3) return;
		const auto* p = reinterpret_cast<const uint8_t*>(text.data());
		const size_t n = text.size();

		uint8_t a = 0;
		uint8_t b = 0;
		int run = 0;

		for (size_t i = 0; i < n; ++i)
		{
			const uint8_t raw = p[i];
			if (!is_trigram_byte(raw))
			{
				run = 0;
				continue;
			}
			const uint8_t c = fold_ascii(raw);
			if (run < 2)
			{
				a = b;
				b = c;
				++run;
				continue;
			}

			// Skip pure whitespace trigrams ("   ") which appear in almost every file and carry no selectivity
			if (!(a == ' ' && b == ' ' && c == ' '))
			{
				const uint32_t key = pack_trigram(a, b, c);
				if (!_tri_overflow)
				{
					size_t slot = static_cast<size_t>((key * 2654435761u) >> 18) & (trigram_slots - 1);
					bool inserted = false;
					for (int probe = 0; probe < 8; ++probe)
					{
						if (_tri_stamps[slot] != _stamp)
						{
							_tri_stamps[slot] = _stamp;
							_tri_keys[slot] = key;
							_trigrams.push_back(key);
							inserted = true;
							break;
						}
						if (_tri_keys[slot] == key)
						{
							inserted = true;
							break;
						}
						slot = (slot + 1) & (trigram_slots - 1);
					}
					if (!inserted)
					{
						_tri_overflow = true;
						_trigrams.push_back(key);
					}
				}
				else
				{
					_trigrams.push_back(key);
				}
			}
			a = b;
			b = c;
		}
	}

	void file_token_collector::finish_file()
	{
		if (_ident_overflow)
		{
			std::ranges::sort(_idents);
			_idents.erase(std::unique(_idents.begin(), _idents.end()), _idents.end());
		}
		if (_tri_overflow)
		{
			std::ranges::sort(_trigrams);
			_trigrams.erase(std::unique(_trigrams.begin(), _trigrams.end()), _trigrams.end());
		}
	}

	size_t reverse_index::byte_size() const noexcept
	{
		return _arena.size() + _ident_keys.size() * sizeof(uint64_t) + _ident_offsets.size() * sizeof(uint32_t) +
		       _trigram_keys.size() * sizeof(uint32_t) + _trigram_offsets.size() * sizeof(uint32_t) +
		       _trigram_counts.size() * sizeof(uint16_t) + _sorted_file_order.size() * sizeof(uint32_t);
	}

	void reverse_index::decode_range(const uint32_t begin_off, const uint32_t end_off, std::vector<uint32_t>& out) const
	{
		out.clear();
		if (end_off <= begin_off || end_off > _arena.size()) return;
		out.reserve(end_off - begin_off);
		const uint8_t* data = _arena.data();
		size_t pos = begin_off;
		const size_t end = end_off;
		uint32_t prev = 0;
		bool first = true;
		while (pos < end)
		{
			const uint32_t delta = read_varint(data, end, pos);
			prev = first ? delta : prev + delta;
			first = false;
			out.push_back(prev);
		}
	}

	std::vector<uint32_t> reverse_index::files_with_ident(const std::string_view ident) const
	{
		std::vector<uint32_t> out;
		if (ident.size() < 2 || _ident_keys.empty()) return out;
		const uint64_t key = hash_ident(ident);
		const auto it = std::ranges::lower_bound(_ident_keys, key);
		if (it == _ident_keys.end() || *it != key) return out;
		const auto idx = static_cast<size_t>(it - _ident_keys.begin());
		decode_range(_ident_offsets[idx], _ident_offsets[idx + 1], out);
		return out;
	}

	std::optional<std::vector<uint32_t>> reverse_index::candidate_files_for_substring(const std::string_view query) const
	{
		if (query.size() < 3) return std::nullopt;

		struct tri_hit
		{
			uint32_t begin_off = 0;
			uint32_t end_off = 0;
			uint16_t count = 0;
		};
		std::vector<tri_hit> hits;
		hits.reserve(query.size());
		std::vector<uint32_t> seen;
		seen.reserve(query.size());

		const auto* p = reinterpret_cast<const uint8_t*>(query.data());
		uint8_t a = 0, b = 0;
		int run = 0;
		for (size_t i = 0; i < query.size(); ++i)
		{
			const uint8_t raw = p[i];
			if (!is_trigram_byte(raw))
			{
				run = 0;
				continue;
			}
			const uint8_t c = fold_ascii(raw);
			if (run < 2)
			{
				a = b;
				b = c;
				++run;
				continue;
			}
			if (!(a == ' ' && b == ' ' && c == ' '))
			{
				const uint32_t key = pack_trigram(a, b, c);
				if (std::ranges::find(seen, key) == seen.end())
				{
					seen.push_back(key);
					const auto it = std::ranges::lower_bound(_trigram_keys, key);
					if (it == _trigram_keys.end() || *it != key) return std::vector<uint32_t>{};
					const auto idx = static_cast<size_t>(it - _trigram_keys.begin());
					hits.push_back({_trigram_offsets[idx], _trigram_offsets[idx + 1], _trigram_counts[idx]});
				}
			}
			a = b;
			b = c;
		}

		if (hits.empty()) return std::nullopt;

		std::ranges::sort(hits, [](const tri_hit& l, const tri_hit& r) { return l.count < r.count; });

		std::vector<uint32_t> acc;
		decode_range(hits[0].begin_off, hits[0].end_off, acc);
		if (acc.empty() || hits.size() == 1) return acc;

		std::vector<uint32_t> next_list;
		std::vector<uint32_t> tmp;
		const size_t limit = std::min<size_t>(hits.size(), 12);
		for (size_t i = 1; i < limit && !acc.empty(); ++i)
		{
			decode_range(hits[i].begin_off, hits[i].end_off, next_list);
			tmp.clear();
			tmp.reserve(std::min(acc.size(), next_list.size()));
			std::ranges::set_intersection(acc, next_list, std::back_inserter(tmp));
			acc.swap(tmp);
		}
		return acc;
	}

	bool reverse_index::contains_file(const core::file_path& path) const
	{
		if (_sorted_file_order.empty()) return false;
		const auto target = path.str();
		size_t lo = 0;
		size_t hi = _sorted_file_order.size();
		while (lo < hi)
		{
			const size_t mid = lo + (hi - lo) / 2;
			const int cmp = core::icmp(files[_sorted_file_order[mid]].str(), target);
			if (cmp == 0) return true;
			if (cmp < 0) lo = mid + 1;
			else hi = mid;
		}
		return false;
	}

	namespace
	{
		// Monotonic 64-bucket partition for 24-bit folded ASCII trigrams: spreads 'a'..'z' across 52 buckets
		// (2 per letter, split on second char >= 'm') while preserving strict bucket monotonicity in k.
		[[nodiscard]] size_t trigram_bucket_of(const uint32_t k) noexcept
		{
			const uint32_t a = (k >> 16) & 0xFFu;
			const uint32_t b = (k >> 8) & 0xFFu;
			if (a < 'a')
			{
				const uint32_t off = a > 0x20u ? a - 0x20u : 0u;
				return std::min<size_t>(9u, (off * 10u) / 65u);
			}
			if (a <= 'z') return 10u + static_cast<size_t>(a - 'a') * 2u + (b >= 'm' ? 1u : 0u);
			return a < 0x7Du ? 62u : 63u;
		}

		// Parallel 64-bucket MSB radix partition + sort + VByte compression into compact parallel flat arrays.
		// Pre-counts bucket sizes (zero bucket reallocations) and frees per-file token vectors during scatter.
		template <typename KeyT, typename BucketFn, typename VisitFn>
		void build_compact_postings_parallel(const size_t workers, BucketFn&& bucket_of, VisitFn&& visit_pairs,
		                                     std::vector<KeyT>& keys_out, std::vector<uint32_t>& offsets_out,
		                                     std::vector<uint16_t>* counts_out, std::vector<uint8_t>& arena_out)
		{
			constexpr size_t num_buckets = 64;
			std::array<size_t, num_buckets> bucket_counts{};
			size_t total_pairs = 0;
			visit_pairs(false, [&](const KeyT key, const uint32_t)
			{
				++bucket_counts[bucket_of(key) & (num_buckets - 1)];
				++total_pairs;
			});
			if (total_pairs == 0)
			{
				offsets_out.push_back(static_cast<uint32_t>(arena_out.size()));
				return;
			}

			std::array<std::vector<std::pair<KeyT, uint32_t>>, num_buckets> buckets;
			for (size_t b = 0; b < num_buckets; ++b) buckets[b].reserve(bucket_counts[b]);

			visit_pairs(true, [&](const KeyT key, const uint32_t fid)
			{ buckets[bucket_of(key) & (num_buckets - 1)].emplace_back(key, fid); });

			struct compressed_bucket
			{
				std::vector<KeyT> keys;
				std::vector<uint32_t> offsets;
				std::vector<uint16_t> counts;
				std::vector<uint8_t> bytes;
			};
			std::array<compressed_bucket, num_buckets> done;

			auto process_bucket = [&](const size_t b)
			{
				auto& pairs = buckets[b];
				if (pairs.empty()) return;
				std::ranges::sort(pairs);

				auto& out = done[b];
				out.keys.reserve(pairs.size() / 4 + 16);
				out.offsets.reserve(pairs.size() / 4 + 16);
				if (counts_out) out.counts.reserve(pairs.size() / 4 + 16);
				out.bytes.reserve(pairs.size() * 3 / 2 + 16);

				for (size_t p = 0; p < pairs.size();)
				{
					const KeyT key = pairs[p].first;
					const uint32_t start_off = static_cast<uint32_t>(out.bytes.size());
					uint32_t count = 0;
					uint32_t prev = 0;
					bool first = true;
					while (p < pairs.size() && pairs[p].first == key)
					{
						const uint32_t fid = pairs[p].second;
						if (first || fid > prev)
						{
							append_varint(out.bytes, first ? fid : fid - prev);
							prev = fid;
							first = false;
							++count;
						}
						++p;
					}
					out.keys.push_back(key);
					out.offsets.push_back(start_off);
					if (counts_out) out.counts.push_back(static_cast<uint16_t>(std::min<uint32_t>(count, 65535u)));
				}
				pairs.clear();
				pairs.shrink_to_fit();
			};

			if (workers <= 1)
			{
				for (size_t b = 0; b < num_buckets; ++b) process_bucket(b);
			}
			else
			{
				std::atomic<size_t> next_b{0};
				std::vector<std::thread> threads;
				threads.reserve(workers);
				for (size_t w = 0; w < workers; ++w)
				{
					threads.emplace_back([&]
					{
						for (;;)
						{
							const size_t b = next_b.fetch_add(1, std::memory_order_relaxed);
							if (b >= num_buckets) break;
							process_bucket(b);
						}
					});
				}
				for (auto& t : threads) t.join();
			}

			size_t total_entries = 0;
			size_t total_bytes = 0;
			for (const auto& cb : done)
			{
				total_entries += cb.keys.size();
				total_bytes += cb.bytes.size();
			}
			keys_out.reserve(total_entries);
			offsets_out.reserve(total_entries + 1);
			if (counts_out) counts_out->reserve(total_entries);
			arena_out.reserve(arena_out.size() + total_bytes);

			for (auto& cb : done)
			{
				if (cb.keys.empty()) continue;
				const uint32_t base_off = static_cast<uint32_t>(arena_out.size());
				arena_out.insert(arena_out.end(), cb.bytes.begin(), cb.bytes.end());
				keys_out.insert(keys_out.end(), cb.keys.begin(), cb.keys.end());
				for (const uint32_t o : cb.offsets) offsets_out.push_back(base_off + o);
				if (counts_out) counts_out->insert(counts_out->end(), cb.counts.begin(), cb.counts.end());
				cb = {};
			}
			offsets_out.push_back(static_cast<uint32_t>(arena_out.size()));
		}
	}

	std::shared_ptr<const reverse_index> reverse_index::build(std::vector<core::file_path> paths,
	                                                          std::vector<file_tokens> per_file)
	{
		auto idx = std::make_shared<reverse_index>();
		idx->files = std::move(paths);
		idx->_sorted_file_order.resize(idx->files.size());
		for (uint32_t i = 0; i < static_cast<uint32_t>(idx->files.size()); ++i) idx->_sorted_file_order[i] = i;
		std::ranges::sort(idx->_sorted_file_order, [&](const uint32_t a, const uint32_t b)
		{ return core::icmp(idx->files[a].str(), idx->files[b].str()) < 0; });

		if (per_file.empty()) return idx;

		const auto hw = std::thread::hardware_concurrency();
		const size_t workers = per_file.size() < 64 ? 1u : std::clamp<size_t>(hw ? hw : 4u, 2u, 8u);

		// Free per-file ident vectors on the last pass to keep peak RAM low!
		build_compact_postings_parallel<uint64_t>(
			workers, [](const uint64_t k) { return static_cast<size_t>(k >> 58); },
			[&](const bool release, auto&& emit)
		{
			for (auto& ft : per_file)
			{
				for (const uint64_t h : ft.idents) emit(h, ft.file_id);
				if (release)
				{
					ft.idents.clear();
					ft.idents.shrink_to_fit();
				}
			}
		},
			idx->_ident_keys, idx->_ident_offsets, nullptr, idx->_arena);

		build_compact_postings_parallel<uint32_t>(
			workers, trigram_bucket_of,
			[&](const bool release, auto&& emit)
		{
			for (auto& ft : per_file)
			{
				for (const uint32_t tri : ft.trigrams) emit(tri, ft.file_id);
				if (release)
				{
					ft.trigrams.clear();
					ft.trigrams.shrink_to_fit();
				}
			}
		},
			idx->_trigram_keys, idx->_trigram_offsets, &idx->_trigram_counts, idx->_arena);

		idx->_ident_keys.shrink_to_fit();
		idx->_ident_offsets.shrink_to_fit();
		idx->_trigram_keys.shrink_to_fit();
		idx->_trigram_offsets.shrink_to_fit();
		idx->_trigram_counts.shrink_to_fit();
		idx->_arena.shrink_to_fit();
		return idx;
	}
}
