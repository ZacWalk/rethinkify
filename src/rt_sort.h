// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: a stable sort of records in memory, for the modules that would otherwise reach for <stdlib.h>'s qsort, which
// dd's docs/c.md keeps to the allocator and the tests.

#ifndef RT_SORT_H
#define RT_SORT_H

#include "rt_base.h"

#include <stddef.h>
#include <stdint.h>

// Orders two records: below zero when a comes first, zero when they are equal, above zero when b comes first.
typedef int32_t rt_compare_fn(const void* a, const void* b);

// Sorts count records of size bytes each in place, equal ones keeping their order. The merge's buffer comes from the
// allocator in use (rt_alloc); when it is refused the sort still finishes, by insertion, in quadratic time.
void rt_sort(void* items, size_t count, size_t size, rt_compare_fn* compare);

#endif
