// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the cases' side of dd_test. A case is a function of an rt_test_run, which carries the dd_test, an arena on the
// test's tally for what the case writes for itself, and a folder of the case's own for the files it writes, made under
// the temporary folder when first asked for and removed with everything in it when the case ends. While a case runs, the
// application's allocator (rt_alloc) is the test's tally, so a leak anywhere fails the case.

#ifndef RT_TEST_SUPPORT_H
#define RT_TEST_SUPPORT_H

#include "rt_base.h"

#include "dd_test.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct rt_test_run rt_test_run;

typedef void rt_test_fn(rt_test_run* run);

// Runs fn as the test t: the arena, the allocator and the folder are set up around it and taken down after it.
void rt_test_case(dd_test* t, rt_test_fn* fn);

// The test the case runs as.
dd_test* rt_test_of(rt_test_run* run);

// Each returns true when the expectation holds. Otherwise it records message, with the expected and actual values after
// it as "{message}: expected '{}', got '{}'", and returns false.
bool rt_test_expect_true(rt_test_run* run, bool value, dd_string message);
bool rt_test_expect_equal_string(rt_test_run* run, dd_string expected, dd_string actual, dd_string message);
bool rt_test_expect_equal_size(rt_test_run* run, size_t expected, size_t actual, dd_string message);
bool rt_test_expect_equal_i64(rt_test_run* run, int64_t expected, int64_t actual, dd_string message);

// Text a case writes for itself: a message, or a path it needs. It lasts for the case.
dd_arena* rt_test_arena(rt_test_run* run);

// A file a case may write: its path, in the case's own folder. name is a plain file name, or a relative path whose folders
// the case makes. False, with the reason recorded as the case's failure, when the folder cannot be made.
bool rt_test_file(rt_test_run* run, dd_string name, dd_string* path);

// Writes bytes to path, replacing what is there, and reads a file's whole bytes into the case's arena. A failure is recorded
// as the case's failure, and the call returns false.
bool rt_test_write_file(rt_test_run* run, dd_string path, dd_view_u8 bytes);
bool rt_test_read_file(rt_test_run* run, dd_string path, dd_view_u8* bytes);

#endif
