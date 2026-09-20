// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "rt_alloc.h"

#include "libdesktop/sys/heap.h"
#include "libdesktop/sys/listing.h"
#include "libdesktop/text/json.h"

#include <stddef.h>

static const dd_allocator* installed;

const dd_allocator* rt_alloc(void)
{
	return installed != NULL ? installed : sys_heap_allocator();
}

void rt_alloc_use(const dd_allocator* alloc)
{
	installed = alloc;
}

const dd_block* rt_pack(dd_layout_fn* layout, const void* draft, const uint32_t magic, const uint32_t version)
{
	dd_pack pack = dd_pack_alloc(rt_alloc());
	const dd_block* out = NULL;
	if (dd_pack_make(layout, draft, magic, version, &pack, &out) != DD_OK)
	{
		return NULL;
	}
	return out;
}

void rt_block_free(const dd_block* block)
{
	dd_block_free(block, rt_alloc());
}

dd_status rt_json_parse(const dd_string text, dd_arena* scratch, const txt_json** out, dd_error* error)
{
	dd_pack pack = dd_pack_alloc(rt_alloc());
	*out = NULL;
	return txt_json_parse(text, scratch, &pack, out, error);
}

void rt_json_free(const txt_json* doc)
{
	if (doc != NULL)
	{
		dd_block_free(&doc->block, rt_alloc());
	}
}
dd_status rt_listing(const dd_string folder, dd_arena* scratch, const dd_block** out, dd_error* error)
{
	dd_pack pack = dd_pack_alloc(rt_alloc());
	*out = NULL;
	if (scratch != NULL)
	{
		const dd_arena_mark mark = dd_arena_save(scratch);
		const dd_status status = sys_listing_list(folder, false, scratch, &pack, out, error);
		dd_arena_restore(scratch, mark);
		return status;
	}
	dd_arena own;
	dd_arena_init_growable(&own, rt_alloc(), 0);
	const dd_status status = sys_listing_list(folder, false, &own, &pack, out, error);
	dd_arena_free(&own);
	return status;
}
