// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Owner: WP9. Internal to rt_review: shared by rt_review.c and rt_review_model.c. No other module includes it.

#ifndef RT_REVIEW_MODEL_H
#define RT_REVIEW_MODEL_H

#include "rt_base.h"

#include "rt_code.h"
#include "rt_review.h"
#include "rt_reviewinputs.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// The magics and versions of the two blocks this package packs: RREV, the review model; RCKP, a checkpoint.
#define RT_REVIEW_MAGIC UINT32_C(0x56455252)
#define RT_REVIEW_MODEL_VERSION 3u
#define RT_CHECKPOINT_MAGIC UINT32_C(0x504B4352)
#define RT_CHECKPOINT_VERSION 2u

// The flags of an entry record.
enum
{
	RT_REV_FLAG_TEST = 1,
	RT_REV_FLAG_CODE = 2,
	RT_REV_FLAG_BINARY = 4,
	RT_REV_FLAG_NEW = 8,
	RT_REV_FLAG_DELETED = 16,
};

// The records of the RREV block. Strings are refs into the block; the arrays are refs of records. Field order keeps each record
// a whole number of 8-byte words.
typedef struct rev_entry_rec
{
	dd_ref path;
	dd_ref key;
	dd_ref rel_path;
	dd_ref repo_name;
	dd_span added_ranges;
	uint32_t code;
	uint32_t flags;
	uint64_t text_hash;
	int32_t added_lines;
	int32_t removed_lines;
} rev_entry_rec;

// The RREV block's head, at its start: the arrays, their counts and the totals.
typedef struct rev_header
{
	dd_block block;
	dd_span entries;
	dd_span by_path; // uint32_t entry indices, sorted by path key (then index): what a path's lookup searches
	int64_t checkpoint_time;
	uint32_t since_checkpoint;
	int32_t added;
	int32_t removed;
	uint32_t reserved;
} rev_header;

// The RCKP block: a checkpoint's HEADs by repository path, and the texts it kept by path key (sorted by the key's lowercase).
typedef struct rckp_head_rec
{
	dd_ref repo;
	dd_ref oid;
} rckp_head_rec;

typedef struct rckp_text_rec
{
	dd_ref key;
	dd_ref text;
	bool exists;
} rckp_text_rec;

typedef struct rckp_header
{
	dd_block block;
	int64_t time;
	dd_span heads;
	dd_span texts;
	uint32_t head_count;
	uint32_t text_count;
} rckp_header;

// The model as the job builds it in its scratch: the entries, by path.
typedef struct rev_entry
{
	dd_string path;
	dd_string key;
	dd_string rel_path;
	dd_string repo_name;
	uint32_t code;
	bool is_test;
	bool is_code;
	bool is_binary;
	bool is_new;
	bool is_deleted;
	uint64_t text_hash;
	rt_range_view added_ranges;
	int32_t added_lines;
	int32_t removed_lines;
} rev_entry;

typedef struct rev_model
{
	rev_entry* entries;
	size_t count;
	bool since_checkpoint;
	int64_t checkpoint_time;
	int32_t added;
	int32_t removed;
} rev_model;

// Model building (rt_review_model.c). The entries and their text live in scratch: the caller packs the model before it restores
// scratch.
dd_status rev_model_build(const rt_review_candidate* candidates, size_t count, dd_arena* scratch, rev_model* out);
dd_status rev_model_pack(const rev_model* model, dd_arena* scratch, const dd_block** out);
typedef struct rev_checkpoint_file
{
	dd_string key;
	dd_string text;
	bool exists;
} rev_checkpoint_file;

dd_status rev_checkpoint_pack(int64_t time, const dd_string* repos, const dd_string* heads, size_t head_count,
                              const rev_checkpoint_file* files, size_t file_count, dd_arena* scratch,
                              const dd_block** out);

// The arrays of a RREV block, each with its count; null with count 0 for a null block.
const rev_entry_rec* rev_entries_of(const dd_block* model, size_t* count);
const uint32_t* rev_by_path_of(const dd_block* model, size_t* count);

// Pure helpers, shared with the job and the tests.
bool rev_is_test_path(dd_string rel_path);
bool rev_is_binary(dd_string text);
uint64_t rev_hash_text(dd_string text);
dd_string rev_path_key(dd_arena* arena, dd_string path);

// The prompt for the notes. baseline is the first sentence's label.
dd_status rev_prompt_write(const rt_note* notes, size_t note_count, dd_string baseline, dd_arena* arena,
                           dd_string* out);

#endif
