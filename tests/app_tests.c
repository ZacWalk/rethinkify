// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// The document slots of the application: what is open, what is evicted to make room, and what stays.

#include "rt_app.h"

#include "rt_test_support.h"

#include "rt_util.h"

#include "libdesktop/text/buffer.h"

#include <stdio.h>
#include <string.h>

static dd_string path_number(rt_test_run* run, int32_t number)
{
	char text[64];
	snprintf(text, sizeof text, "%sf%" PRId32 ".txt", rt_host_is_windows() ? "C:\\docs\\" : "/docs/", number);
	const size_t n = strlen(text);
	uint8_t* p = dd_arena_alloc_uninit(rt_test_arena(run), n + 1, 1);
	if (p == NULL) return dd_string_cstr("f.txt");
	memcpy(p, text, n + 1);
	return ld_string_make(p, n);
}

static void should_evict_unused_documents(rt_test_run* run)
{
	static rt_docs docs;
	memset(&docs, 0, sizeof docs);
	docs.active = RT_RESIDENT_DOCUMENTS;

	rt_doc* opened[RT_RESIDENT_DOCUMENTS + 6];
	for (int32_t i = 0; i < RT_RESIDENT_DOCUMENTS; ++i)
	{
		if (rt_doc_new(path_number(run, i), &opened[i]) != DD_OK) return;
		rt_docs_add(&docs, opened[i]);
	}
	rt_test_expect_equal_size(run, RT_RESIDENT_DOCUMENTS, docs.count, dd_string_cstr("the set is full"));

	// The first document is edited and unsaved: it is pinned, and the clean ones go in turn, oldest first.
	txt_buffer_set_modified(rt_doc_buffer(opened[0]), true);
	rt_doc* evicted[6];
	for (int32_t i = 0; i < 6; ++i)
	{
		if (rt_doc_new(path_number(run, RT_RESIDENT_DOCUMENTS + i), &opened[RT_RESIDENT_DOCUMENTS + i]) != DD_OK)
			return;
		evicted[i] = rt_docs_add(&docs, opened[RT_RESIDENT_DOCUMENTS + i]);
	}
	for (int32_t i = 0; i < 6; ++i)
	{
		rt_test_expect_true(run, evicted[i] == opened[i + 1],
		                    dd_string_cstr("the least recently used clean document goes"));
	}
	rt_test_expect_equal_size(run, RT_RESIDENT_DOCUMENTS, docs.count, dd_string_cstr("the set holds its capacity"));
	rt_test_expect_true(run, rt_docs_find(&docs, path_number(run, 0)) == opened[0],
	                    dd_string_cstr("the modified document stays"));
	rt_test_expect_true(run, rt_docs_active(&docs) == opened[RT_RESIDENT_DOCUMENTS + 5],
	                    dd_string_cstr("the newest is active"));

	for (int32_t i = 0; i < 6; ++i) rt_doc_free(evicted[i]);
	for (int32_t i = 0; i < RT_RESIDENT_DOCUMENTS + 6; ++i)
	{
		if (i >= 1 && i <= 6) continue;
		rt_doc* doc = rt_docs_remove(&docs, opened[i]);
		if (doc != NULL) rt_doc_free(doc);
	}
}

static void should_make_a_document_active_when_it_is_used(rt_test_run* run)
{
	static rt_docs docs;
	memset(&docs, 0, sizeof docs);
	docs.active = RT_RESIDENT_DOCUMENTS;
	rt_doc* first = NULL;
	rt_doc* second = NULL;
	if (rt_doc_new(path_number(run, 1), &first) != DD_OK || rt_doc_new(path_number(run, 2), &second) != DD_OK) return;
	rt_docs_add(&docs, first);
	rt_docs_add(&docs, second);
	rt_test_expect_true(run, rt_docs_active(&docs) == second, dd_string_cstr("the newest is active"));
	rt_test_expect_true(run, rt_docs_use(&docs, first), dd_string_cstr("an open document can be used"));
	rt_test_expect_true(run, rt_docs_active(&docs) == first, dd_string_cstr("the used document is active"));
	rt_test_expect_true(run, rt_docs_add(&docs, first) == NULL && rt_docs_active(&docs) == first,
	                    dd_string_cstr("adding an open document makes it active and adds nothing"));
	rt_doc* removed = rt_docs_remove(&docs, second);
	rt_test_expect_true(run, removed == second && rt_docs_find(&docs, path_number(run, 2)) == NULL,
	                    dd_string_cstr("a removed document is no longer open"));
	rt_doc_free(removed);
	rt_doc_free(rt_docs_remove(&docs, first));
}

static void should_evict_unused_documents_case(dd_test* t)
{
	rt_test_case(t, should_evict_unused_documents);
}

static void should_make_a_document_active_when_it_is_used_case(dd_test* t)
{
	rt_test_case(t, should_make_a_document_active_when_it_is_used);
}

static const dd_test_case cases[] = {
	{"should_evict_unused_documents", should_evict_unused_documents_case},
	{"should_make_a_document_active_when_it_is_used", should_make_a_document_active_when_it_is_used_case},
};

const dd_test_suite rt_app_suite = {"app", cases, sizeof cases / sizeof cases[0]};
