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
#include "rt_deps.h"
#include "rt_review.h"
#include "rt_reviewinputs.h"
#include "rt_signals.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// The magics and versions of the two blocks this package packs: RREV, the review model; RCKP, a checkpoint.
#define RT_REVIEW_MAGIC UINT32_C(0x56455252)
#define RT_REVIEW_MODEL_VERSION 2u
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

// A dependency's registry answer as the job receives it: the key the verdict cache names it by, and the answer when one is cached.
typedef struct rt_review_verdict
{
	dd_string key;
	rt_deps_ecosystem eco;
	dd_string name;
	bool found;
	rt_dep_verdict verdict;
} rt_review_verdict;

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
	int32_t priority;
	int32_t worst;
	int32_t warnings;
	int32_t cautions;
	int32_t added_lines;
	int32_t removed_lines;
	int32_t complexity_delta;
	uint32_t signal_first;
	uint32_t signal_count;
	uint32_t function_first;
	uint32_t function_count;
	uint32_t dep_first;
	uint32_t dep_count;
} rev_entry_rec;

typedef struct rev_signal_rec
{
	int32_t kind;
	int32_t level;
	int32_t line;
	int32_t other_line;
	dd_ref symbol;
	dd_ref message;
	dd_ref evidence;
	dd_ref other_path;
} rev_signal_rec;

typedef struct rev_function_rec
{
	dd_ref name;
	dd_ref scope;
	int32_t line;
	int32_t end_line;
	int32_t old_complexity;
	int32_t new_complexity;
	int32_t old_nesting;
	int32_t new_nesting;
	int32_t old_lines;
	int32_t new_lines;
} rev_function_rec;

typedef struct rev_dep_rec
{
	dd_ref key;
	dd_ref name;
	dd_ref version;
	int32_t ecosystem;
	int32_t line;
	uint32_t has_verdict; // the registry's answer was cached when the review ran: no check is pending for it
	uint32_t reserved;
} rev_dep_rec;

// The RREV block's head, at its start: the arrays, their counts and the totals.
typedef struct rev_header
{
	dd_block block;
	dd_span entries;
	dd_span signals;
	dd_span functions;
	dd_span deps;
	dd_span by_path; // uint32_t entry indices, sorted by path key (then index): what a path's lookup searches
	uint32_t entry_count;
	uint32_t signal_count;
	uint32_t function_count;
	uint32_t dep_count;
	int64_t checkpoint_time;
	uint32_t since_checkpoint;
	int32_t added;
	int32_t removed;
	int32_t complexity_delta;
	int32_t warnings;
	int32_t cautions;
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

// The model as the job builds it in its scratch: entries in model order, each with its signals, functions and dependencies.
typedef struct rev_dep
{
	dd_string key;
	rt_deps_ecosystem eco;
	dd_string name;
	dd_string version;
	int32_t line;
	bool has_verdict;
} rev_dep;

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
	rt_signal* signals; // the report's signals, then the dependencies', in severity order then line
	size_t signal_count;
	const rt_function_change* functions;
	size_t function_count;
	rev_dep* deps;
	size_t dep_count;
	int32_t added_lines;
	int32_t removed_lines;
	int32_t complexity_delta;
	int32_t warnings;
	int32_t cautions;
	rt_signal_level worst;
	int32_t priority;
} rev_entry;

typedef struct rev_model
{
	rev_entry* entries;
	size_t count;
	bool since_checkpoint;
	int64_t checkpoint_time;
	int32_t added;
	int32_t removed;
	int32_t complexity_delta;
	int32_t warnings;
	int32_t cautions;
} rev_model;

// What the job gives the model builder.
typedef struct rev_build_args
{
	const rt_review_candidate* candidates;
	size_t candidate_count;
	const rt_signal_queries* queries;
	const rt_signal_limits* limits;
	const rt_review_verdict* verdicts;
	size_t verdict_count;
	int32_t today;
	rt_signal_work* work;
} rev_build_args;

// Model building (rt_review_model.c). The entries and their text live in scratch: the caller packs the model before it restores
// scratch.
dd_status rev_model_build(const rev_build_args* args, dd_arena* scratch, rev_model* out);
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
const rev_signal_rec* rev_signals_of(const dd_block* model, size_t* count);
const rev_function_rec* rev_functions_of(const dd_block* model, size_t* count);
const rev_dep_rec* rev_deps_of(const dd_block* model, size_t* count);
const uint32_t* rev_by_path_of(const dd_block* model, size_t* count);

// Pure helpers, shared with the job and the tests.
bool rev_is_test_path(dd_string rel_path);
bool rev_is_binary(dd_string text);
uint64_t rev_hash_text(dd_string text);
dd_string rev_path_key(dd_arena* arena, dd_string path);
dd_string rev_dependency_key(dd_arena* arena, rt_deps_ecosystem eco, dd_string name);

// The prompt for the notes and the findings in the block's entries not marked reviewed (review_model.cpp's make_prompt).
// reviewed[i] says entry i is marked reviewed as its text is now; baseline is the first sentence's label.
dd_status rev_prompt_write(const dd_block* model, const rt_note* notes, size_t note_count, dd_string baseline,
                           const bool* reviewed, dd_arena* arena, dd_string* out);

#endif
