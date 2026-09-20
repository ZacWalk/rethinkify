// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "rt_test_support.h"

#include "rt_path.h"

#include "libdesktop/sys/file.h"
#include "libdesktop/sys/listing.h"
#include "libdesktop/sys/path.h"
#include "libdesktop/sys/sync.h"
#include "libdesktop/sys/system.h"
#include "libdesktop/sys/time.h"
#include "libdesktop/sys/transfer.h"

#include <stdio.h>
#include <string.h>

enum
{
	RT_TEST_TEXT_CLIP = 256,
	RT_TEST_ARENA_CHUNK = 64 * 1024,
};

static const char RT_TEST_FOLDER_PREFIX[] = "rethinkify-test-";
static const int64_t RT_TEST_STALE = INT64_C(24) * 60 * 60 * 10000000; // a case's folder left a day ago is swept

struct rt_test_run
{
	dd_test* t;
	dd_arena arena;   // what a case writes for itself, freed when the case ends
	dd_string folder; // the case's folder for test files, empty until the case asks for one
	bool folder_tried;
	bool folder_failed;
};

static sys_mutex tally_lock;
static bool swept;

static void lock_tally(void* ctx)
{
	sys_mutex_lock_exclusive(ctx);
}

static void unlock_tally(void* ctx)
{
	sys_mutex_unlock_exclusive(ctx);
}

static dd_string clip(const dd_string s)
{
	return ld_string_make(s.p, s.len > RT_TEST_TEXT_CLIP ? RT_TEST_TEXT_CLIP : s.len);
}

// The first failure of the case is kept in t->message; later ones are counted.
static void record(rt_test_run* run, const dd_string message, const dd_string expected, const dd_string actual,
                   const bool values)
{
	dd_test* t = run->t;
	if (!dd_test_first_failure(t))
	{
		return;
	}
	const dd_string e = clip(expected);
	const dd_string a = clip(actual);
	const dd_string m = clip(message);
	if (values)
	{
		(void)snprintf(t->message, sizeof t->message, "%.*s: expected '%.*s', got '%.*s'", (int32_t)m.len,
		               (const char*)m.p, (int32_t)e.len, (const char*)e.p, (int32_t)a.len, (const char*)a.p);
	}
	else
	{
		(void)snprintf(t->message, sizeof t->message, "%.*s", (int32_t)m.len, (const char*)m.p);
	}
}

static bool fail_with(rt_test_run* run, const char* text)
{
	record(run, dd_string_cstr(text), (dd_string){0}, (dd_string){0}, false);
	return false;
}

dd_test* rt_test_of(rt_test_run* run)
{
	return run->t;
}

bool rt_test_expect_true(rt_test_run* run, const bool value, const dd_string message)
{
	run->t->checks += 1;
	if (value)
	{
		return true;
	}
	record(run, message, dd_string_cstr("true"), dd_string_cstr("false"), true);
	return false;
}

bool rt_test_expect_equal_string(rt_test_run* run, const dd_string expected, const dd_string actual,
                                 const dd_string message)
{
	run->t->checks += 1;
	if (expected.len == actual.len && (expected.len == 0 || memcmp(expected.p, actual.p, expected.len) == 0))
	{
		return true;
	}
	record(run, message, expected, actual, true);
	return false;
}

bool rt_test_expect_equal_size(rt_test_run* run, const size_t expected, const size_t actual, const dd_string message)
{
	run->t->checks += 1;
	if (expected == actual)
	{
		return true;
	}
	char e[32];
	char a[32];
	const int32_t en = snprintf(e, sizeof e, "%zu", expected);
	const int32_t an = snprintf(a, sizeof a, "%zu", actual);
	record(run, message, ld_string_make((const uint8_t*)e, (size_t)en), ld_string_make((const uint8_t*)a, (size_t)an),
	       true);
	return false;
}

bool rt_test_expect_equal_i64(rt_test_run* run, const int64_t expected, const int64_t actual, const dd_string message)
{
	run->t->checks += 1;
	if (expected == actual)
	{
		return true;
	}
	char e[32];
	char a[32];
	const int32_t en = snprintf(e, sizeof e, "%" PRId64, expected);
	const int32_t an = snprintf(a, sizeof a, "%" PRId64, actual);
	record(run, message, ld_string_make((const uint8_t*)e, (size_t)en), ld_string_make((const uint8_t*)a, (size_t)an),
	       true);
	return false;
}

dd_arena* rt_test_arena(rt_test_run* run)
{
	return &run->arena;
}

// Removes the folder with everything in it. It is one a case made, under the temporary folder.
static void remove_folder(const dd_string folder, dd_arena* scratch)
{
	sys_transfer_result result;
	memset(&result, 0, sizeof result);
	dd_error error;
	memset(&error, 0, sizeof error);
	const dd_string paths[] = {folder};
	(void)sys_delete_items(ld_view_string_make(paths, 1), SYS_DELETE_PERMANENT, NULL, scratch, &result, &error);
}

static bool temp_folder(dd_arena* arena, dd_string* temp)
{
	const dd_slice_u8 storage = dd_arena_bytes(arena, RT_PATH_MAX);
	if (storage.p == NULL)
	{
		return false;
	}
	dd_error error;
	memset(&error, 0, sizeof error);
	return sys_folder_path(SYS_FOLDER_TEMP, storage, temp, &error) == DD_OK;
}

// The rethinkify-test folders a killed run left behind more than a day ago, in the temporary folder, are removed: once
// a run, before its first folder is made.
static void sweep_stale(dd_arena* scratch)
{
	dd_string temp;
	if (!temp_folder(scratch, &temp))
	{
		return;
	}
	const dd_block* listing = NULL;
	dd_error error;
	memset(&error, 0, sizeof error);
	if (rt_listing(temp, scratch, &listing, &error) != DD_OK)
	{
		return;
	}
	size_t count = 0;
	const sys_entry* entries = sys_listing_entries(listing, &count);
	const int64_t now = sys_utc_now();
	const size_t prefix = sizeof RT_TEST_FOLDER_PREFIX - 1;
	for (size_t i = 0; i < count; ++i)
	{
		const dd_string name = sys_listing_name(listing, &entries[i]);
		if (name.len <= prefix || memcmp(name.p, RT_TEST_FOLDER_PREFIX, prefix) != 0)
		{
			continue;
		}
		if (entries[i].modified == SYS_TIME_UNSET || now - entries[i].modified < RT_TEST_STALE)
		{
			continue;
		}
		dd_string path = {0};
		if (rt_path_join(scratch, temp, name, &path) == DD_OK && path.p != NULL)
		{
			remove_folder(path, scratch);
		}
	}
	rt_block_free(listing);
}

// A folder under the temporary folder with a name no other case has, made for this case.
static bool make_folder(rt_test_run* run)
{
	if (!swept)
	{
		swept = true;
		const dd_arena_mark mark = dd_arena_save(&run->arena);
		sweep_stale(&run->arena);
		dd_arena_restore(&run->arena, mark);
	}
	uint8_t random[8];
	dd_error error;
	memset(&error, 0, sizeof error);
	if (sys_random_bytes(ld_slice_u8_make(random, sizeof random), &error) != DD_OK)
	{
		return false;
	}
	uint8_t name[sizeof RT_TEST_FOLDER_PREFIX + 16];
	size_t n = 0;
	for (; RT_TEST_FOLDER_PREFIX[n] != 0; ++n)
	{
		name[n] = (uint8_t)RT_TEST_FOLDER_PREFIX[n];
	}
	static const char digits[] = "0123456789abcdef";
	for (size_t i = 0; i < sizeof random; ++i)
	{
		name[n++] = (uint8_t)digits[random[i] >> 4];
		name[n++] = (uint8_t)digits[random[i] & 15];
	}
	dd_string temp;
	if (!temp_folder(&run->arena, &temp))
	{
		return false;
	}
	dd_string folder;
	if (rt_path_join(&run->arena, temp, ld_string_make(name, n), &folder) != DD_OK)
	{
		return false;
	}
	if (sys_dir_create_chain(folder, &error) != DD_OK)
	{
		return false;
	}
	run->folder = folder;
	return true;
}

bool rt_test_file(rt_test_run* run, const dd_string name, dd_string* path)
{
	if (!run->folder_tried)
	{
		run->folder_tried = true;
		if (!make_folder(run))
		{
			run->folder_failed = true;
			(void)fail_with(run, "The test's own folder could not be made.");
		}
	}
	if (run->folder_failed)
	{
		return false;
	}
	return rt_path_join(&run->arena, run->folder, name, path) == DD_OK;
}

bool rt_test_write_file(rt_test_run* run, const dd_string path, const dd_view_u8 bytes)
{
	sys_open_mode mode;
	memset(&mode, 0, sizeof mode);
	mode.access = SYS_ACCESS_WRITE;
	mode.disposition = SYS_CREATE_ALWAYS;
	mode.share = SYS_SHARE_ALL;
	mode.sequential = true;
	sys_file file;
	dd_error error;
	memset(&file, 0, sizeof file);
	memset(&error, 0, sizeof error);
	if (sys_file_open(path, mode, &file, &error) != DD_OK)
	{
		return fail_with(run, "The test file could not be written.");
	}
	size_t at = 0;
	bool ok = true;
	while (ok && at < bytes.len)
	{
		size_t done = 0;
		ok = sys_file_write_at(&file, at, ld_view_u8_make(bytes.p + at, bytes.len - at), &done, &error) == DD_OK &&
		     done > 0;
		at += done;
	}
	sys_file_close(&file);
	return ok || fail_with(run, "The test file could not be written in full.");
}

bool rt_test_read_file(rt_test_run* run, const dd_string path, dd_view_u8* bytes)
{
	sys_open_mode mode;
	memset(&mode, 0, sizeof mode);
	mode.access = SYS_ACCESS_READ;
	mode.disposition = SYS_OPEN_EXISTING;
	mode.share = SYS_SHARE_ALL;
	mode.sequential = true;
	sys_file file;
	dd_error error;
	memset(&file, 0, sizeof file);
	memset(&error, 0, sizeof error);
	if (sys_file_open(path, mode, &file, &error) != DD_OK)
	{
		return fail_with(run, "The test file could not be read.");
	}
	uint64_t size = 0;
	if (sys_file_size(&file, &size, &error) != DD_OK || size > (uint64_t)RT_DOCUMENT_LOAD_MAX * 4)
	{
		sys_file_close(&file);
		return fail_with(run, "The test file has no size, or is too large for a test.");
	}
	uint8_t* p = dd_arena_alloc_uninit(&run->arena, size == 0 ? 1 : (size_t)size, 1);
	if (p == NULL)
	{
		sys_file_close(&file);
		return fail_with(run, "The test file does not fit in the case's arena.");
	}
	size_t got = 0;
	bool ok = true;
	while (ok && got < size)
	{
		size_t done = 0;
		ok = sys_file_read_at(&file, got, ld_slice_u8_make(p + got, (size_t)size - got), &done, &error) == DD_OK &&
		     done > 0;
		got += done;
	}
	sys_file_close(&file);
	if (!ok)
	{
		return fail_with(run, "The test file could not be read in full.");
	}
	*bytes = ld_view_u8_make(p, (size_t)size);
	return true;
}

void rt_test_case(dd_test* t, rt_test_fn* fn)
{
	// The pool's workers allocate from the tally too, so its counts are locked.
	t->tally.lock = lock_tally;
	t->tally.unlock = unlock_tally;
	t->tally.lock_ctx = &tally_lock;
	rt_alloc_use(t->alloc);

	rt_test_run run;
	memset(&run, 0, sizeof run);
	run.t = t;
	dd_arena_init_growable(&run.arena, t->alloc, RT_TEST_ARENA_CHUNK);
	fn(&run);
	if (run.folder.len != 0)
	{
		remove_folder(run.folder, &run.arena);
	}
	dd_arena_free(&run.arena);

	rt_alloc_use(NULL);
	t->tally.lock = NULL;
	t->tally.unlock = NULL;
	t->tally.lock_ctx = NULL;
}
