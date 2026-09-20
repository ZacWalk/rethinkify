// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Owner: WP10. The contract drafted by the design owner (rethinkify-design.md, sections 2.1, 2.7, 3.1 and 5). The owner refines
// this header and keeps its functions; a change to one is asked of the design owner first.

// Purpose: the Explore models (explore_model.cpp): the pipeline, the treemap, the graphs, Tarjan's components and NCCD, the
// dependency structure matrix, the hotspots, Code Health, the timeline and the change briefing. One RT_JOB_EXPLORE job builds
// the model for the workspace; the views read it, and the agent's explore tools read its JSON.

#ifndef RT_EXPLORE_H
#define RT_EXPLORE_H

#include "rt_base.h"

#include "rt_explore_model.h"
#include "rt_job.h"

#include "libdesktop/text/json_write.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// The five lenses (explore_model.h's lens).
typedef enum rt_explore_lens
{
	RT_LENS_MAP = 0,
	RT_LENS_CHANGES,
	RT_LENS_DEPENDENCIES,
	RT_LENS_HOTSPOTS,
	RT_LENS_TRENDS,
	RT_LENS_COUNT,
} rt_explore_lens;

// The colourings of the map (explore_model.h's color_mode).
typedef enum rt_explore_color
{
	RT_COLOR_LANGUAGE = 0,
	RT_COLOR_HEAT,
	RT_COLOR_HEALTH,
	RT_COLOR_GIT,
	RT_COLOR_FINDINGS,
	RT_COLOR_COUNT,
} rt_explore_color;

// The scopes of the dependency lens (explore_model.h's dep_scope).
typedef enum rt_explore_dep_scope
{
	RT_DEP_INCLUDES = 0,
	RT_DEP_ACTIVE_FILE,
	RT_DEP_REPOS,
	RT_DEP_TARGETS,
	RT_DEP_DSM,
	RT_DEP_SCOPE_COUNT,
} rt_explore_dep_scope;

// One build in flight: the packed request its job reads, and the index it holds. A slot is free once its job's delivery
// has been handled: its input taken and its index released.
typedef struct rt_explore_slot
{
	rt_input input;      // the packed request (RXIN); the job's take releases it
	rt_input* index;     // the symbol index retained for the run; null for none; released when the delivery is handled
	uint32_t generation; // the ticket's generation, which matches the delivery to its slot
} rt_explore_slot;

// The Explore models' state (rt_app.explore): the newest model, the lens, colouring and scope chosen, whether Explore is
// the document pane, and the builds in flight.
typedef struct rt_explore_state
{
	const dd_block* model; // the packed model of the newest RT_JOB_EXPLORE result
	uint32_t generation;   // the newest build requested; a result with another generation is dropped
	bool running;          // a RT_JOB_EXPLORE job is out
	bool shown;            // Explore is the document pane (F4)
	bool build_wanted;     // a build was asked for and has not started, because its slot or the job queue was busy
	bool build_armed;      // the shell timer that asks for the wanted build again is set
	rt_explore_lens lens;
	rt_explore_color color;
	rt_explore_dep_scope dep_scope;
	const dd_block* focus; // the file Explore centres on instead of the active document (a path block); null for none
	rt_explore_slot slots[RT_JOB_QUEUE_MAX]; // build n is in slot n % RT_JOB_QUEUE_MAX
	uint32_t started;                        // builds accepted so far
} rt_explore_state;

// Starts RT_JOB_EXPLORE over the workspace (rebuild_explore_model). DD_OK with nothing started when there is no root;
// DD_LIMIT when the job queue is full or the slot the build would take is still held.
dd_status rt_explore_build(void);

// Builds again when the model is wanted: Explore is shown or the sidebar's overview is (the invalidation of
// explore_model). The flow calls it for RT_INVALID_EXPLORE. A build that is refused as busy stays wanted: the shell's timer
// (rt_explore_timer) and each delivery ask again, so a refresh is never dropped; repeated refreshes make one build.
void rt_explore_refresh(void);

// The shell's timer for a wanted build (RT_ACT_SHELL_TIMER_EXPLORE): asks for it again.
void rt_explore_timer(void);

void rt_explore_reset_workspace(void);

// RT_JOB_EXPLORE: a model has arrived. A result with a stale generation is dropped; the block is freed either way.
void rt_explore_job_done(rt_ticket ticket, const dd_block* result);

// The model of the newest build, or null while none has arrived.
const dd_block* rt_explore_model(void);

// Chooses the lens, colouring or dependency scope the view shows.
void rt_explore_set_lens(rt_explore_lens lens);
void rt_explore_set_color(rt_explore_color color);
void rt_explore_set_dep_scope(rt_explore_dep_scope scope);

// The file Explore centres on in place of the active document (explore_focus_file); empty clears it. DD_NO_MEMORY
// keeps the one before.
dd_status rt_explore_set_focus(dd_string path);

// The explicit pivot, or the active document when no pivot has been chosen. Valid until either changes.
dd_string rt_explore_focus_path(void);

// The agent's explore_info tool: the JSON of the workspace's structure, written into arena.
dd_status rt_explore_info_json(dd_arena* arena, dd_string* json);

// The agent's change_briefing tool: the JSON briefing of the workspace's changes, written into arena.
dd_status rt_explore_briefing_json(dd_arena* arena, dd_string* json);

// The agent's code_quality tool: the JSON Code Health report, written into arena.
dd_status rt_explore_quality_json(dd_arena* arena, dd_string* json);

// Shows the Explore view, or returns to the document when it is shown (F4), recording the move for Back.
void rt_explore_toggle(void);

// Shows or hides the Explore view (show_explore): showing it starts the histories when none has run, and a build.
void rt_explore_show(bool show);

// True when the Explore view is the document pane.
bool rt_explore_shown(void);

// Releases the builds' retained indexes and frees the model and the focus. At exit, after rt_jobs_stop.
void rt_explore_free(void);

// The counts /index prints of a model (explore_model's files, total_include_edges and hotspots), and the tiles of its
// benchmark map, laid out at 700 by 680 with 18-pixel headers and 4-pixel culling, with that layout's time.
typedef struct rt_explore_counts
{
	size_t files;
	size_t include_edges;
	size_t hotspots;
	size_t tiles;
	double treemap_ms;
} rt_explore_counts;

// DD_NOT_FOUND, with every count zero, unless model is a model block (rt_explore_model() after a build).
dd_status rt_explore_counts_of(const dd_block* model, rt_explore_counts* out);

// ---- The request's snapshot (the job's input) ----------------------------------------------------------------------------

// Packs req into one input block (RXIN) from rt_alloc(): every string and record copied, and req's histories block with
// them. req's index is not copied: the job holds it.
dd_status rt_explore_pack_request(const rt_explore_request* req, const dd_block** out);

// The request a packed input holds, its strings and records pointing into input and its arrays in arena; index is the
// symbol index the job holds (null for none). DD_MALFORMED unless input is an input block.
dd_status rt_explore_unpack_request(const dd_block* input, const dd_block* index, dd_arena* arena,
                                    rt_explore_request* out);

// ---- The agent's answers over a model --------------------------------------------------------------------------------

// The explore_info members of model, into the object json has open: the lens and scope shown, the graph they show, and
// the model's Health, NCCD, cycle and size counts. Nothing is written for a null model.
void rt_explore_info_write(const dd_block* model, rt_explore_lens lens, rt_explore_dep_scope scope,
                           txt_json_writer* json);

// The text explore_info's summary ends with: ", N symbols, Health ... edges", in arena; empty for a null model.
dd_status rt_explore_info_summary(const dd_block* model, dd_arena* arena, dd_string* text);

// The change_briefing document of model (change_briefing_result): the totals, at most max_files changed files, the
// blast radius, the temporal warnings and the least healthy files, with baseline named; summary gets its one line, in
// arena. A null model writes the empty briefing.
dd_status rt_explore_briefing_write(const dd_block* model, dd_string baseline, uint32_t max_files,
                                    txt_json_writer* json, dd_arena* arena, dd_string* summary);

// What code_quality audits: one file, or the workspace or a folder of it.
typedef struct rt_explore_quality_query
{
	dd_string path;   // a file to audit alone; empty for the workspace
	dd_string prefix; // a workspace-relative folder, '/' separated and ending in '/', to scope the audit; empty for all
	bool exclude_tests;
	bool exclude_generated;
	uint32_t limit; // rows per list, 1 to 50
} rt_explore_quality_query;

// The code_quality document of model (code_quality_result), with index (null for none) for the complex functions;
// summary gets its one line, in arena. A null model writes {"ready":false}. DD_NOT_FOUND, with summary naming the
// file, when query's path is no file of the model: nothing is written then.
dd_status rt_explore_quality_write(const dd_block* model, const dd_block* index, const rt_explore_quality_query* query,
                                   txt_json_writer* json, dd_arena* arena, dd_string* summary);

#endif
