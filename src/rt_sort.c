// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "rt_sort.h"

#include "rt_alloc.h"

#include <string.h>

enum
{
	RT_SORT_RUN = 16,       // runs this short are sorted by insertion before the merges
	RT_SORT_SWAP_MAX = 256, // a record up to this size moves through the stack buffer
};

static void move_record(uint8_t* to, const uint8_t* from, const size_t size)
{
	memmove(to, from, size);
}

// Insertion sort of [first, last): stable, since a record moves only past those that compare above it.
static void insertion_sort(uint8_t* base, const size_t first, const size_t last, const size_t size,
                           rt_compare_fn* compare, uint8_t* held)
{
	for (size_t i = first + 1; i < last; ++i)
	{
		size_t j = i;
		move_record(held, base + i * size, size);
		while (j > first && compare(base + (j - 1) * size, held) > 0)
		{
			move_record(base + j * size, base + (j - 1) * size, size);
			--j;
		}
		move_record(base + j * size, held, size);
	}
}

// Insertion sort of records too large for the stack buffer: each step swaps two neighbours, byte by byte.
static void insertion_sort_large(uint8_t* base, const size_t count, const size_t size, rt_compare_fn* compare)
{
	for (size_t i = 1; i < count; ++i)
	{
		for (size_t j = i; j > 0 && compare(base + (j - 1) * size, base + j * size) > 0; --j)
		{
			uint8_t* a = base + (j - 1) * size;
			uint8_t* b = base + j * size;
			for (size_t k = 0; k < size; ++k)
			{
				const uint8_t t = a[k];
				a[k] = b[k];
				b[k] = t;
			}
		}
	}
}

void rt_sort(void* items, const size_t count, const size_t size, rt_compare_fn* compare)
{
	if (items == NULL || count < 2 || size == 0)
	{
		return;
	}
	uint8_t* base = items;
	if (size > RT_SORT_SWAP_MAX)
	{
		insertion_sort_large(base, count, size, compare);
		return;
	}
	uint8_t held[RT_SORT_SWAP_MAX];
	for (size_t first = 0; first < count; first += RT_SORT_RUN)
	{
		const size_t last = first + RT_SORT_RUN < count ? first + RT_SORT_RUN : count;
		insertion_sort(base, first, last, size, compare, held);
	}
	if (count <= RT_SORT_RUN)
	{
		return;
	}

	const dd_allocator* alloc = rt_alloc();
	const size_t bytes = count * size;
	uint8_t* other = dd_alloc(alloc, bytes);
	if (other == NULL)
	{
		insertion_sort(base, 0, count, size, compare, held);
		return;
	}
	uint8_t* from = base;
	uint8_t* to = other;
	for (size_t width = RT_SORT_RUN; width < count; width *= 2)
	{
		for (size_t left = 0; left < count; left += 2 * width)
		{
			const size_t mid = left + width < count ? left + width : count;
			const size_t right = left + 2 * width < count ? left + 2 * width : count;
			size_t i = left;
			size_t j = mid;
			size_t k = left;
			while (i < mid && j < right)
			{
				// Equal records take the left run's first, which keeps the sort stable
				if (compare(from + j * size, from + i * size) < 0)
				{
					memcpy(to + k * size, from + j * size, size);
					++j;
				}
				else
				{
					memcpy(to + k * size, from + i * size, size);
					++i;
				}
				++k;
			}
			if (i < mid)
			{
				memcpy(to + k * size, from + i * size, (mid - i) * size);
			}
			if (j < right)
			{
				memcpy(to + k * size, from + j * size, (right - j) * size);
			}
		}
		uint8_t* swap = from;
		from = to;
		to = swap;
	}
	if (from != base)
	{
		memcpy(base, from, bytes);
	}
	dd_free(alloc, other, bytes);
}
