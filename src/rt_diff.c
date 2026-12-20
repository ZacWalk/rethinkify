// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Owner: WP4. Myers' greedy line diff and the rows built from it (diff.cpp). The forward and backward passes break ties as
// the C++ program does, so the same two texts, or the same line ids, give the same steps and the same rows. Every table
// lives in the caller's arena, which the caller restores: nothing is allocated per line.

#include "rt_diff.h"

#include <string.h>

enum
{
	// Lines beyond this are refused: the diff's indices are 32-bit and its tables are twice the lines in size.
	RT_DIFF_LINES_MAX = 1 << 29,
};

// One side of a diff, in an arena: a key per line, equal exactly when the lines are equal, and the line's bytes where the
// key is only a fold of them. line is null where a line is its own key, as a line id is.
typedef struct diff_side
{
	const uint32_t* key;
	const dd_string* line;
	size_t len;
} diff_side;

// Equal lines have equal keys; where two keys agree the bytes decide.
static uint32_t fold_hash(dd_string line)
{
	uint64_t h = UINT64_C(1469598103934665603);
	for (size_t i = 0; i < line.len; ++i) h = (h ^ line.p[i]) * UINT64_C(1099511628211);
	return (uint32_t)(h ^ (h >> 32));
}

static size_t count_lines(dd_string text)
{
	size_t n = 0;
	for (size_t i = 0; i < text.len; ++i)
		if (text.p[i] == '\n') ++n;
	if (text.len != 0 && text.p[text.len - 1] != '\n') ++n;
	return n;
}

// The bytes from `from` up to the line feed at `to`, without a carriage return before the feed.
static dd_string line_between(dd_string text, size_t from, size_t to)
{
	dd_string line = ld_string_sub(text, from, to - from);
	if (line.len != 0 && line.p[line.len - 1] == '\r') line.len -= 1;
	return line;
}

static dd_status split_lines(dd_arena* arena, dd_string text, diff_side* out)
{
	const size_t count = count_lines(text);
	if (count > RT_DIFF_LINES_MAX) return DD_LIMIT;
	dd_string* line = dd_arena_array(arena, count + 1, sizeof *line, _Alignof(dd_string));
	uint32_t* key = dd_arena_array(arena, count + 1, sizeof *key, _Alignof(uint32_t));
	if (line == NULL || key == NULL) return DD_NO_MEMORY;

	size_t n = 0;
	size_t start = 0;
	for (size_t pos = 0; pos < text.len; ++pos)
	{
		if (text.p[pos] != '\n') continue;
		line[n] = line_between(text, start, pos);
		key[n] = fold_hash(line[n]);
		++n;
		start = pos + 1;
	}
	if (start < text.len)
	{
		line[n] = line_between(text, start, text.len);
		key[n] = fold_hash(line[n]);
		++n;
	}
	out->key = key;
	out->line = line;
	out->len = n;
	return DD_OK;
}

static bool same_line(diff_side a, size_t x, diff_side b, size_t y)
{
	if (a.key[x] != b.key[y]) return false;
	return a.line == NULL || dd_string_eq(a.line[x], b.line[y]);
}

static diff_side side_part(diff_side s, size_t from, size_t len)
{
	diff_side part;
	part.key = s.key != NULL ? s.key + from : NULL;
	part.line = s.line != NULL ? s.line + from : NULL;
	part.len = len;
	return part;
}

// The furthest reach of diagonal kk at round step - 1, as the forward pass stored it.
static int32_t reach(const int32_t* before, int32_t kk, int32_t step)
{
	return before[kk + step - 1];
}

// A copy of the furthest reaches of round d: the forward pass keeps one slice per round for the walk back.
static int32_t* copy_round(dd_arena* arena, const int32_t* v, int32_t d)
{
	const size_t count = (size_t)(2 * d + 1);
	int32_t* slice = dd_arena_array(arena, count, sizeof *slice, _Alignof(int32_t));
	if (slice != NULL) memcpy(slice, v, count * sizeof *slice);
	return slice;
}

// The edit script that turns a into b, one op for each line kept, removed or added (RT_DIFF_SAME, RT_DIFF_REMOVED or
// RT_DIFF_ADDED), in order. Where it takes more than max_edits, it is every line of a removed and every line of b added.
// ops holds at least a.len + b.len bytes.
static dd_status edit_script(dd_arena* arena, diff_side a, diff_side b, size_t max_edits, uint8_t* ops, size_t* ops_len)
{
	const int32_t n = (int32_t)a.len;
	const int32_t m = (int32_t)b.len;
	const int32_t limit = (n + m < (int32_t)max_edits) ? n + m : (int32_t)max_edits;
	const int32_t offset = limit + 1;
	int32_t* v = dd_arena_array(arena, (size_t)(2 * limit + 3), sizeof *v, _Alignof(int32_t));
	int32_t** trace = dd_arena_array(arena, (size_t)limit + 1, sizeof *trace, _Alignof(int32_t*));
	if (v == NULL || trace == NULL) return DD_NO_MEMORY;

	for (int32_t d = 0; d <= limit; ++d)
	{
		for (int32_t k = -d; k <= d; k += 2)
		{
			int32_t x = (k == -d || (k != d && v[offset + k - 1] < v[offset + k + 1])) ? v[offset + k + 1]
			                                                                           : v[offset + k - 1] + 1;
			int32_t y = x - k;
			while (x < n && y < m && same_line(a, (size_t)x, b, (size_t)y))
			{
				++x;
				++y;
			}
			v[offset + k] = x;
			if (x < n || y < m) continue;

			// Walk back from the end, step by step, to where each step began.
			trace[d] = copy_round(arena, v + offset - d, d);
			if (trace[d] == NULL) return DD_NO_MEMORY;
			size_t out = 0;
			x = n;
			y = m;
			for (int32_t step = d; step > 0; --step)
			{
				const int32_t* before = trace[step - 1];
				const int32_t here = x - y;
				const int32_t from = (here == -step ||
				                      (here != step && reach(before, here - 1, step) < reach(before, here + 1, step)))
				                         ? here + 1
				                         : here - 1;
				const int32_t from_x = reach(before, from, step);
				const int32_t from_y = from_x - from;
				while (x > from_x && y > from_y)
				{
					ops[out++] = RT_DIFF_SAME;
					--x;
					--y;
				}
				if (x == from_x)
				{
					ops[out++] = RT_DIFF_ADDED;
					--y;
				}
				else
				{
					ops[out++] = RT_DIFF_REMOVED;
					--x;
				}
			}
			while (x > 0 && y > 0)
			{
				ops[out++] = RT_DIFF_SAME;
				--x;
				--y;
			}
			for (size_t i = 0, j = out; i + 1 < j; ++i, --j)
			{
				const uint8_t swap = ops[i];
				ops[i] = ops[j - 1];
				ops[j - 1] = swap;
			}
			*ops_len = out;
			return DD_OK;
		}
		trace[d] = copy_round(arena, v + offset - d, d);
		if (trace[d] == NULL) return DD_NO_MEMORY;
	}

	// Too different to be worth aligning: all of a replaced by all of b.
	size_t out = 0;
	for (size_t i = 0; i < a.len; ++i) ops[out++] = RT_DIFF_REMOVED;
	for (size_t i = 0; i < b.len; ++i) ops[out++] = RT_DIFF_ADDED;
	*ops_len = out;
	return DD_OK;
}

// The lines both keep at the start and at the end cost the algorithm nothing: their counts.
static void common_bounds(diff_side a, diff_side b, size_t* prefix, size_t* suffix)
{
	size_t p = 0;
	while (p < a.len && p < b.len && same_line(a, p, b, p)) ++p;
	size_t s = 0;
	while (s < a.len - p && s < b.len - p && same_line(a, a.len - 1 - s, b, b.len - 1 - s)) ++s;
	*prefix = p;
	*suffix = s;
}

static dd_status split_both(dd_arena* arena, dd_string before, dd_string after, diff_side* a, diff_side* b)
{
	dd_status st = split_lines(arena, before, a);
	if (st != DD_OK) return st;
	return split_lines(arena, after, b);
}

dd_status rt_diff_split(dd_arena* arena, dd_string text, const dd_string** lines, size_t* count)
{
	diff_side side;
	const dd_status st = split_lines(arena, text, &side);
	if (st != DD_OK) return st;
	*lines = side.line;
	*count = side.len;
	return DD_OK;
}

dd_status rt_diff_lines(dd_arena* arena, dd_string before, dd_string after, rt_diff_edits* out)
{
	diff_side a;
	diff_side b;
	dd_status st = split_both(arena, before, after, &a, &b);
	if (st != DD_OK) return st;

	size_t prefix = 0;
	size_t suffix = 0;
	common_bounds(a, b, &prefix, &suffix);
	uint8_t* ops = dd_arena_array(arena, a.len + b.len + 1, 1, 1);
	rt_diff_edit* steps = dd_arena_array(arena, a.len + b.len + 1, sizeof *steps, _Alignof(rt_diff_edit));
	if (ops == NULL || steps == NULL) return DD_NO_MEMORY;

	size_t ops_len = 0;
	st = edit_script(arena, side_part(a, prefix, a.len - prefix - suffix),
	                 side_part(b, prefix, b.len - prefix - suffix), RT_DIFF_MAX_EDITS, ops, &ops_len);
	if (st != DD_OK) return st;

	size_t count = 0;
	for (size_t i = 0; i < prefix; ++i)
	{
		steps[count].kind = RT_DIFF_SAME;
		steps[count].before = (int32_t)i;
		steps[count].after = (int32_t)i;
		++count;
	}
	size_t x = prefix;
	size_t y = prefix;
	for (size_t i = 0; i < ops_len; ++i)
	{
		steps[count].kind = ops[i];
		steps[count].before = ops[i] == RT_DIFF_ADDED ? -1 : (int32_t)x;
		steps[count].after = ops[i] == RT_DIFF_REMOVED ? -1 : (int32_t)y;
		if (ops[i] != RT_DIFF_ADDED) ++x;
		if (ops[i] != RT_DIFF_REMOVED) ++y;
		++count;
	}
	for (size_t i = 0; i < suffix; ++i)
	{
		steps[count].kind = RT_DIFF_SAME;
		steps[count].before = (int32_t)x;
		steps[count].after = (int32_t)y;
		++x;
		++y;
		++count;
	}
	out->p = steps;
	out->len = count;
	return DD_OK;
}

// Appends the rows of one run of removed and added lines. A run is shown a row at a time, the lines replaced across from
// their replacements, and what is left of the longer side has a gap across from it.
static void flush_run(rt_diff_row* rows, size_t* count, const int32_t* removed, size_t removed_len,
                      const int32_t* added, size_t added_len)
{
	const size_t run = removed_len > added_len ? removed_len : added_len;
	for (size_t i = 0; i < run; ++i)
	{
		rt_diff_row row;
		row.left = i < removed_len ? removed[i] : -1;
		row.right = i < added_len ? added[i] : -1;
		row.kind = (uint8_t)(row.left >= 0 && row.right >= 0 ? RT_DIFF_CHANGED
		                     : row.left >= 0                 ? RT_DIFF_REMOVED
		                                                     : RT_DIFF_ADDED);
		rows[(*count)++] = row;
	}
}

// The rows of two sides: the common prefix and suffix as same rows, and the middle as the script's steps, with runs of
// removed and added lines paired a row at a time.
static dd_status rows_of(dd_arena* arena, diff_side a, diff_side b, size_t max_edits, rt_diff_rows* out)
{
	size_t prefix = 0;
	size_t suffix = 0;
	common_bounds(a, b, &prefix, &suffix);
	uint8_t* ops = dd_arena_array(arena, a.len + b.len + 1, 1, 1);
	rt_diff_row* rows = dd_arena_array(arena, a.len + b.len + 1, sizeof *rows, _Alignof(rt_diff_row));
	int32_t* removed = dd_arena_array(arena, a.len + 1, sizeof *removed, _Alignof(int32_t));
	int32_t* added = dd_arena_array(arena, b.len + 1, sizeof *added, _Alignof(int32_t));
	if (ops == NULL || rows == NULL || removed == NULL || added == NULL) return DD_NO_MEMORY;

	size_t ops_len = 0;
	dd_status st = edit_script(arena, side_part(a, prefix, a.len - prefix - suffix),
	                           side_part(b, prefix, b.len - prefix - suffix), max_edits, ops, &ops_len);
	if (st != DD_OK) return st;

	size_t count = 0;
	for (size_t i = 0; i < prefix; ++i)
	{
		rt_diff_row row = {(int32_t)i, (int32_t)i, RT_DIFF_SAME};
		rows[count++] = row;
	}
	size_t x = prefix;
	size_t y = prefix;
	size_t removed_len = 0;
	size_t added_len = 0;
	for (size_t i = 0; i < ops_len; ++i)
	{
		if (ops[i] == RT_DIFF_SAME)
		{
			flush_run(rows, &count, removed, removed_len, added, added_len);
			removed_len = 0;
			added_len = 0;
			rt_diff_row row = {(int32_t)x, (int32_t)y, RT_DIFF_SAME};
			rows[count++] = row;
			++x;
			++y;
		}
		else if (ops[i] == RT_DIFF_REMOVED)
		{
			removed[removed_len++] = (int32_t)x;
			++x;
		}
		else
		{
			added[added_len++] = (int32_t)y;
			++y;
		}
	}
	flush_run(rows, &count, removed, removed_len, added, added_len);

	for (size_t i = 0; i < suffix; ++i)
	{
		rt_diff_row row = {(int32_t)x, (int32_t)y, RT_DIFF_SAME};
		rows[count++] = row;
		++x;
		++y;
	}
	out->p = rows;
	out->len = count;
	return DD_OK;
}

dd_status rt_diff_side_by_side_max(dd_arena* arena, dd_string before, dd_string after, size_t max_edits,
                                   rt_diff_rows* out)
{
	diff_side a;
	diff_side b;
	dd_status st = split_both(arena, before, after, &a, &b);
	if (st != DD_OK) return st;
	return rows_of(arena, a, b, max_edits, out);
}

dd_status rt_diff_side_by_side(dd_arena* arena, dd_string before, dd_string after, rt_diff_rows* out)
{
	return rt_diff_side_by_side_max(arena, before, after, RT_DIFF_MAX_EDITS, out);
}

dd_status rt_diff_side_by_side_keys(dd_arena* arena, dd_view_u32 before, dd_view_u32 after, rt_diff_rows* out)
{
	if (before.len > RT_DIFF_LINES_MAX || after.len > RT_DIFF_LINES_MAX) return DD_LIMIT;
	const diff_side a = {before.p, NULL, before.len};
	const diff_side b = {after.p, NULL, after.len};
	return rows_of(arena, a, b, RT_DIFF_MAX_EDITS, out);
}

static bool is_continuation(uint8_t c)
{
	return (c & 0xC0) == 0x80;
}

rt_diff_ends rt_diff_common_ends(dd_string a, dd_string b)
{
	const size_t shortest = a.len < b.len ? a.len : b.len;
	size_t prefix = 0;
	while (prefix < shortest && a.p[prefix] == b.p[prefix]) ++prefix;
	while (prefix > 0 && prefix < a.len && is_continuation(a.p[prefix])) --prefix;

	size_t suffix = 0;
	while (suffix < shortest - prefix && a.p[a.len - 1 - suffix] == b.p[b.len - 1 - suffix]) ++suffix;
	while (suffix > 0 && is_continuation(a.p[a.len - suffix])) --suffix;

	rt_diff_ends ends = {prefix, suffix};
	return ends;
}

size_t rt_diff_change_starts(rt_diff_rows rows, size_t* out, size_t cap)
{
	size_t count = 0;
	for (size_t i = 0; i < rows.len; ++i)
	{
		if (rows.p[i].kind == RT_DIFF_SAME || (i != 0 && rows.p[i - 1].kind != RT_DIFF_SAME)) continue;
		if (count < cap) out[count] = i;
		++count;
	}
	return count;
}

size_t rt_diff_change_count(rt_diff_rows rows)
{
	return rt_diff_change_starts(rows, NULL, 0);
}
