// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Owner: WP7. Stub: the owner replaces the bodies and keeps these signatures.
#include "rt_index.h"

#include "rt_app.h"
#include "rt_explore.h"
#include "rt_flow.h"

#include <string.h>

rt_input* rt_index_input(void)
{
	rt_index_state* state = &rt_state()->index;
	if (state->input == NULL)
	{
		// No build has landed: the first version holds the state's reference, and its block is null (an empty index).
		rt_input_init(&state->versions[0], NULL);
		state->input = &state->versions[0];
	}
	return state->input;
}

// The job's work on the index strand: the sources, read from the job's input, are built into one block on the job's pool with the
// builder of the state. Its result, or null when the build fails, is the job's one delivery.
static void index_job_work(void* ctx, const rt_ticket ticket)
{
	rt_index_job* job = ctx;
	const size_t n = rt_index_sources_count(job->input.block);
	dd_arena arena;
	dd_arena_init_growable(&arena, rt_alloc(), 0);
	const dd_block* result = NULL;
	dd_status st = DD_NO_MEMORY;
	rt_source* list = dd_arena_alloc_uninit(&arena, (n != 0 ? n : 1) * sizeof *list, _Alignof(rt_source));
	if (list != NULL)
	{
		for (size_t i = 0; i < n; ++i)
		{
			list[i].path = rt_index_sources_path(job->input.block, i);
			list[i].size = rt_index_sources_size(job->input.block, i);
		}
		const rt_source_view sources = {list, n};
		st = rt_index_build_block(sources, job->pool, job->builder, &result);
	}
	dd_arena_free(&arena);
	if (st != DD_OK)
	{
		rt_block_free(result);
		result = NULL;
	}
	rt_job_deliver(job->jobs, ticket, result);
}

dd_status rt_index_build(rt_source_view sources)
{
	rt_app* app = rt_state();
	rt_index_state* state = &app->index;
	rt_index_job* job = NULL;
	for (size_t k = 0; k < RT_JOB_QUEUE_MAX && job == NULL; ++k)
	{
		if (rt_input_is_free(&state->jobs[k].input)) job = &state->jobs[k];
	}
	if (job == NULL) return DD_LIMIT;

	const dd_block* sources_block = rt_index_sources_pack(sources);
	if (sources_block == NULL) return DD_NO_MEMORY;
	rt_input_init(&job->input, sources_block);
	job->jobs = &app->jobs;
	job->pool = &app->jobs.pool;
	job->builder = &state->builder;

	const rt_ticket ticket = rt_job_begin(&app->jobs, RT_JOB_INDEX);
	state->generation = ticket.generation;
	const dd_status status = rt_job_run_input(&app->jobs, ticket, &job->input, index_job_work, job);
	if (status != DD_OK)
	{
		rt_input_release(&job->input);
		return status;
	}
	state->building = true;
	return DD_OK;
}

// A build has arrived: it becomes the newest block, unless a newer build has been asked for or no version is free, when it is freed.
// The state's reference to the block it replaces is released, so that block lives on only for the readers that retain it.
void rt_index_job_done(rt_ticket ticket, const dd_block* result)
{
	rt_app* app = rt_state();
	rt_index_state* state = &app->index;
	state->building = rt_job_running(&app->jobs, RT_JOB_INDEX);
	if (result == NULL) return;
	if (!rt_job_is_current(&app->jobs, ticket) || ticket.generation != state->generation)
	{
		rt_block_free(result);
		return;
	}

	rt_input* slot = NULL;
	for (size_t i = 0; i < RT_INDEX_VERSIONS && slot == NULL; ++i)
	{
		if (rt_input_is_free(&state->versions[i])) slot = &state->versions[i];
	}
	if (slot == NULL)
	{
		rt_block_free(result);
		return;
	}
	rt_input_init(slot, result);
	rt_input* previous = state->input;
	state->input = slot;
	state->published = ticket.generation;
	if (previous != NULL) rt_input_release(previous);
	rt_explore_refresh();
	rt_flow_invalidate(RT_INVALID_TITLE | RT_INVALID_STATUS | RT_INVALID_EXPLORE);
}

dd_string rt_index_kind_name(uint8_t kind)
{
	// cpp::to_string's words, in the order of cpp::symbol_kind (rt_symbol_kind has the same numbering).
	static const dd_string words[RT_SYM_COUNT] = {
		DD_STR("unknown"),  DD_STR("namespace"),  DD_STR("class"),    DD_STR("struct"),    DD_STR("union"),
		DD_STR("enum"),     DD_STR("enumerator"), DD_STR("function"), DD_STR("variable"),  DD_STR("alias"),
		DD_STR("concept"),  DD_STR("macro"),      DD_STR("trait"),    DD_STR("interface"), DD_STR("module"),
		DD_STR("property"), DD_STR("delegate"),
	};
	_Static_assert(sizeof words / sizeof words[0] == RT_SYM_COUNT, "a word for every kind");
	return kind < RT_SYM_COUNT ? words[kind] : words[RT_SYM_UNKNOWN];
}

// FNV-1a over the bytes of text: the hash of the name table's slots, as cpp_index.cpp's fnv1a_str.
static uint64_t names_hash(const dd_string text)
{
	uint64_t h = UINT64_C(14695981039346656037);
	for (size_t i = 0; i < text.len; ++i)
	{
		h ^= text.p[i];
		h *= UINT64_C(1099511628211);
	}
	return h;
}

static bool names_grow_blob(rt_names* names, const size_t need)
{
	if (need <= names->blob_cap) return true;
	size_t cap = names->blob_cap == 0 ? 256 : names->blob_cap;
	while (cap < need) cap *= 2;
	uint8_t* grown = dd_arena_grow(names->arena, names->blob, names->blob_cap, cap, 1);
	if (grown == NULL) return false;
	names->blob = grown;
	names->blob_cap = cap;
	return true;
}

static bool names_grow_offsets(rt_names* names, const size_t need)
{
	if (need <= names->offsets_cap) return true;
	size_t cap = names->offsets_cap == 0 ? 64 : names->offsets_cap;
	while (cap < need) cap *= 2;
	uint32_t* grown = dd_arena_grow(names->arena, names->offsets, names->offsets_cap * sizeof(uint32_t),
	                                cap * sizeof(uint32_t), sizeof(uint32_t));
	if (grown == NULL) return false;
	names->offsets = grown;
	names->offsets_cap = cap;
	return true;
}

static bool names_rehash(rt_names* names, const size_t slot_count)
{
	uint32_t* slots = dd_arena_array(names->arena, slot_count, sizeof(uint32_t), sizeof(uint32_t));
	if (slots == NULL) return false;
	const size_t mask = slot_count - 1;
	for (uint32_t id = 1; id < names->count; ++id)
	{
		size_t i = (size_t)(names_hash(rt_names_text(names, id)) & mask);
		while (slots[i] != 0) i = (i + 1) & mask;
		slots[i] = id;
	}
	names->slots = slots;
	names->slot_count = slot_count;
	return true;
}

dd_status rt_names_init(rt_names* names, dd_arena* arena)
{
	*names = (rt_names){0};
	names->arena = arena;
	names->offsets_cap = 2;
	names->offsets = dd_arena_array(arena, 2, sizeof(uint32_t), sizeof(uint32_t));
	names->count = 1;
	names->slot_count = 64;
	names->slots = dd_arena_array(arena, 64, sizeof(uint32_t), sizeof(uint32_t));
	if (names->offsets == NULL || names->slots == NULL)
	{
		names->failed = true;
		return DD_NO_MEMORY;
	}
	return DD_OK;
}

dd_string rt_names_text(const rt_names* names, const uint32_t id)
{
	if (id == 0 || id >= names->count) return (dd_string){0};
	const uint32_t lo = names->offsets[id];
	const uint32_t hi = names->offsets[id + 1];
	return ld_string_make(names->blob + lo, hi - lo);
}

dd_string rt_names_text_of(const void* names, const uint32_t id)
{
	return rt_names_text((const rt_names*)names, id);
}

static size_t names_slot(const rt_names* names, const dd_string text, const uint64_t hash)
{
	const size_t mask = names->slot_count - 1;
	size_t i = (size_t)(hash & mask);
	while (names->slots[i] != 0)
	{
		if (dd_string_eq(rt_names_text(names, names->slots[i]), text)) break;
		i = (i + 1) & mask;
	}
	return i;
}

uint32_t rt_names_find(const rt_names* names, const dd_string text)
{
	if (text.len == 0 || names->slots == NULL) return 0;
	return names->slots[names_slot(names, text, names_hash(text))];
}

uint32_t rt_names_id(rt_names* names, const dd_string text)
{
	if (text.len == 0 || names->failed) return 0;
	const uint64_t hash = names_hash(text);
	size_t i = names_slot(names, text, hash);
	const uint32_t found = names->slots[i];
	if (found != 0) return found;
	if ((names->count + 1) * 10 > names->slot_count * 7)
	{
		if (!names_rehash(names, names->slot_count * 2))
		{
			names->failed = true;
			return 0;
		}
		i = names_slot(names, text, hash);
	}
	if (names->blob_len + text.len > UINT32_MAX || !names_grow_blob(names, names->blob_len + text.len) ||
	    !names_grow_offsets(names, names->count + 2))
	{
		names->failed = true;
		return 0;
	}
	memcpy(names->blob + names->blob_len, text.p, text.len);
	names->blob_len += text.len;
	const uint32_t id = (uint32_t)names->count;
	names->offsets[id + 1] = (uint32_t)names->blob_len;
	names->count += 1;
	names->slots[i] = id;
	return id;
}

void rt_index_stop(void)
{
	rt_index_state* state = &rt_state()->index;
	rt_index_builder_free(&state->builder);
	if (state->input != NULL)
	{
		rt_input_release(state->input);
		state->input = NULL;
	}
}
