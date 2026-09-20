// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the application's allocator (dd's docs/memory.md, "The allocator") - the one door to the heap
// every module, library and layer Rethinkify calls takes memory from - and the few calls built on it: a packed block
// made and freed, and a JSON document parsed and freed. In the program it is sys's heap; a test installs its tally, so
// what a worker packs is counted and a leak fails the test.

#ifndef RT_ALLOC_H
#define RT_ALLOC_H

#include "dd.h"

#include <stdint.h>

typedef struct txt_json txt_json;

// The allocator in use: sys's heap unless rt_alloc_use installed another.
const dd_allocator* rt_alloc(void);

// Installs alloc as the allocator in use, or sys's heap again when alloc is null. Called on the UI thread before any work
// starts: by main, and by a test around each case.
void rt_alloc_use(const dd_allocator* alloc);

// A packed block from the allocator in use, laid out by layout over draft (dd_pack_make), or null when it is refused.
const dd_block* rt_pack(dd_layout_fn* layout, const void* draft, uint32_t magic, uint32_t version);

// Frees a block rt_pack made, or any block packed from rt_alloc(). Null is ignored.
void rt_block_free(const dd_block* block);

// Parses text into a document from the allocator in use (txt_json_parse), with scratch for the parse's working memory.
dd_status rt_json_parse(dd_string text, dd_arena* scratch, const txt_json** out, dd_error* error);

// Frees a document rt_json_parse made. Null is ignored.
void rt_json_free(const txt_json* doc);

// The entries of folder, hidden ones left out (sys_listing_list), in a block from the allocator in use that goes back with
// rt_block_free. scratch is the listing's working memory, or null for an arena of the call's own.
dd_status rt_listing(dd_string folder, dd_arena* scratch, const dd_block** out, dd_error* error);

#endif
