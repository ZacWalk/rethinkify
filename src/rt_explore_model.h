// This Source Code Form is subject to the terms of the Mozilla Public License, v. 2.0. If a copy of the MPL was not
// distributed with this file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the Explore model (explore_model.cpp), built off the UI thread from a snapshot of the workspace: the file
// table, the treemap, the repository, target, include, active-file and impact graphs, Tarjan's components and Lakos's
// NCCD, the dependency structure matrix, Code Health, the hotspots, the timeline and the change briefing. The model is
// one packed block (REXP) with no pointer in it; the accessors below read it, and layout_treemap lays out its tiles.

#ifndef RT_EXPLORE_MODEL_H
#define RT_EXPLORE_MODEL_H

#include "dd.h"

#include "rt_code.h"
#include "rt_git.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum
{
	RT_EXPLORE_MAGIC = 0x50584552u, // "REXP"
	RT_EXPLORE_LAYOUT = 1,
};

// The graphs a model holds (explore_model.h's graph_for, and the change briefing's impact graph).
typedef enum rt_explore_graph_id
{
	RT_GRAPH_INCLUDES = 0,
	RT_GRAPH_ACTIVE_FILE,
	RT_GRAPH_REPOS,
	RT_GRAPH_TARGETS,
	RT_GRAPH_IMPACT,
	RT_GRAPH_COUNT,
} rt_explore_graph_id;

// The roles of a changed file in the briefing (change_review_item.role).
typedef enum rt_explore_role
{
	RT_ROLE_CORE = 0,
	RT_ROLE_LOGIC,
	RT_ROLE_TEST,
	RT_ROLE_CONFIG,
} rt_explore_role;

// A node's place in a change (dep_node.change_role).
typedef enum rt_explore_change_role
{
	RT_CHANGE_NONE = 0,
	RT_CHANGE_CORE,
	RT_CHANGE_IMPL,
	RT_CHANGE_BLAST,
	RT_CHANGE_MISSING_TWIN,
	RT_CHANGE_TEST_UPDATED,
} rt_explore_change_role;

// One file of the workspace (file_record). Its refs resolve with rt_explore_text.
typedef struct rt_explore_file
{
	dd_ref path;     // absolute, as the listing gave it
	dd_ref rel_path; // workspace-relative, '/' separated
	dd_ref name;
	dd_ref worst_fn_name;
	uint64_t bytes;
	int64_t churn_lines;
	uint32_t worst_fn_line; // 1-based
	uint32_t symbols;
	uint32_t total_complexity; // the sum of its functions' Cognitive Complexity
	uint32_t in_degree;        // afferent coupling: the files importing it
	uint32_t out_degree;       // efferent coupling: the files it imports
	uint32_t sum_of_coupling;  // git's temporal co-change weight
	uint32_t modified_day;
	uint32_t commits;
	uint32_t recent_commits_90d;
	uint32_t last_commit_day;
	uint32_t first_day; // its days in the file-days list, newest first (rt_explore_file_days)
	uint32_t day_count;
	int32_t git_added;
	int32_t git_removed;
	int32_t review_added; // what its change since the checkpoint added and removed
	int32_t review_removed;
	float instability;  // Martin's I = Ce / (Ca + Ce)
	float health_score; // Code Health, 1 to 10
	int16_t repo_index; // -1 for none
	int16_t complexity_delta;
	uint16_t max_complexity;
	uint16_t duplicate_blocks;
	uint16_t findings;
	uint8_t cat; // rt_code_category
	uint8_t max_nesting;
	uint8_t git_code; // 0 clean, else M A D R U !
	uint8_t worst_finding;
	bool in_review;
	bool in_cycle;
	bool is_blast_radius;
	bool is_missing_twin;
	bool is_reviewed;
	bool is_test;
	bool is_generated;
} rt_explore_file;

// One node of the treemap (treemap_node): node 0 is the workspace; a folder's children are consecutive.
typedef struct rt_explore_node
{
	dd_ref name;
	dd_ref rel_path;
	uint64_t weight;
	int64_t churn_lines;
	int32_t parent;  // -1 for the root
	int32_t file_id; // -1 for a folder
	uint32_t first_child;
	uint32_t child_count;
	uint32_t file_count;
	uint32_t symbol_count;
	uint32_t commits;
	uint32_t dirty_files;
	uint32_t findings;
	uint32_t blast_files;
	uint32_t missing_twin_files;
	uint32_t cycle_files;
	float avg_health;
	int16_t repo_index;
	uint8_t worst_finding;
	uint8_t dominant_cat;
} rt_explore_node;

// A node of a graph or of the matrix (dep_node).
typedef struct rt_explore_dep_node
{
	dd_ref label;
	dd_ref subtitle;
	int32_t file_id; // -1 for a node that is no file
	uint32_t in_degree;
	uint32_t out_degree;
	uint32_t commits;
	float instability;
	float health_score;
	int16_t repo_index;
	uint8_t cat;
	uint8_t change_role; // rt_explore_change_role
	uint8_t layer;       // 0 foundational, 1 middle, 2 leaf
	bool dirty;
	bool in_cycle;
	uint8_t reserved;
} rt_explore_dep_node;

// An edge: from depends on to.
typedef struct rt_explore_edge
{
	uint32_t from;
	uint32_t to;
	bool in_cycle;
	uint8_t reserved[3];
} rt_explore_edge;

typedef struct rt_explore_graph
{
	dd_span nodes; // rt_explore_dep_node
	dd_span edges; // rt_explore_edge
} rt_explore_graph;

// A file pair that changes together (temporal_pair).
typedef struct rt_explore_couple
{
	uint32_t file_a;
	uint32_t file_b;
	float strength;
	uint16_t shared_commits;
	bool cross_folder;
	uint8_t reserved;
} rt_explore_couple;

// A changed file of the briefing (change_review_item), in review order.
typedef struct rt_explore_item
{
	double priority_score;
	dd_ref missing_test_name;
	uint32_t file_id;
	int32_t added;
	int32_t removed;
	float health_score;
	uint32_t blast_radius_count;
	uint32_t first_symbol; // its changed symbols in the symbol list (rt_explore_item_symbols)
	uint32_t symbol_count;
	uint16_t max_complexity;
	int16_t complexity_delta;
	uint16_t findings;
	uint16_t duplicate_blocks;
	uint8_t role; // rt_explore_role
	uint8_t worst_finding;
	uint8_t max_nesting;
	bool in_cycle;
	bool has_updated_test;
	bool missing_test;
	bool reviewed;
	uint8_t reserved;
} rt_explore_item;

// The change briefing's totals (change_briefing).
typedef struct rt_explore_briefing
{
	int64_t total_added;
	int64_t total_removed;
	dd_span items;              // rt_explore_item
	dd_span symbols;            // dd_ref: the items' changed symbols
	dd_span blast_files;        // uint32 file ids
	dd_span missing_twin_files; // uint32 file ids
	dd_span temporal_warnings;  // dd_ref
	uint32_t total_changed_files;
	uint32_t reviewed_files;
	uint32_t total_changed_functions;
	int32_t net_complexity_delta;
	uint32_t changed_in_cycles;
	uint32_t total_duplicate_blocks;
	uint32_t missing_test_count;
	uint32_t reserved;
} rt_explore_briefing;

// A point of the hotspots chart (hotspot_point), highest score first.
typedef struct rt_explore_hotspot
{
	double score;
	uint32_t file_id;
	float x_norm; // log-normalised size or complexity, 0 to 1
	float y_norm; // log-normalised churn or complexity, 0 to 1
	uint32_t reserved;
} rt_explore_hotspot;

// A commit of a timeline day (timeline_commit_ref).
typedef struct rt_explore_commit
{
	dd_ref repo_name;
	dd_ref hash;
	dd_ref author;
	dd_ref subject;
	int32_t added;
	int32_t removed;
	uint32_t files_touched;
	int16_t repo_index;
	uint16_t reserved;
} rt_explore_commit;

// One day of the timeline (timeline_day), newest first.
typedef struct rt_explore_day
{
	int64_t added;
	int64_t removed;
	uint32_t day;
	uint32_t commits;
	uint32_t first_file; // its files in the day-files list (rt_explore_day_files)
	uint32_t file_count;
	uint32_t first_commit; // its commits in the commit list (rt_explore_day_commits)
	uint32_t commit_count;
	uint32_t category_touches[RT_CODE_COUNT];
	bool from_git;
	uint8_t reserved[3];
} rt_explore_day;

// A burst of work (timeline_burst), newest first.
typedef struct rt_explore_burst
{
	dd_ref label;
	dd_ref repo_name;
	dd_ref oldest_hash;
	dd_ref newest_hash;
	int64_t added;
	int64_t removed;
	uint32_t first_day;
	uint32_t last_day;
	uint32_t commits;
	uint32_t files_touched;
	int16_t repo_index;
	uint16_t reserved[3];
} rt_explore_burst;

// A cycle: one Tarjan component of two files or more, its files in the cycle-files list. Largest first.
typedef struct rt_explore_cycle
{
	uint32_t first;
	uint32_t count;
} rt_explore_cycle;

// A repository of the model.
typedef struct rt_explore_repo
{
	dd_ref path;
	dd_ref name;
} rt_explore_repo;

// The model block's header: the scalars, and where the arrays lie.
typedef struct rt_explore_head
{
	dd_block block;
	dd_ref root_path;
	dd_ref root_name;
	uint64_t max_file_bytes;
	int64_t max_file_churn;
	int64_t max_day_churn;
	int64_t uncommitted_added;
	int64_t uncommitted_removed;
	double nccd;
	dd_span files; // rt_explore_file
	dd_span tree;  // rt_explore_node; tree[0] is the workspace
	rt_explore_graph graphs[RT_GRAPH_COUNT];
	dd_span dsm_nodes;   // rt_explore_dep_node
	dd_span dsm_cells;   // uint8 per row and column: 0 none, 1 a clean dependency, 2 a cycle or an upward one
	dd_span hotspots;    // rt_explore_hotspot
	dd_span days;        // rt_explore_day
	dd_span day_files;   // uint32 file ids
	dd_span commits;     // rt_explore_commit
	dd_span file_days;   // uint32 days
	dd_span bursts;      // rt_explore_burst
	dd_span uncommitted; // uint32 file ids
	dd_span cycles;      // rt_explore_cycle
	dd_span cycle_files; // uint32 file ids
	dd_span couples;     // rt_explore_couple, the 128 strongest
	dd_span raw_edges;   // rt_explore_edge between file ids, sorted and distinct
	dd_span repos;       // rt_explore_repo
	dd_span path_order;  // uint32 file ids, ordered by path (case folded): rt_explore_find_file
	rt_explore_briefing changes;
	uint32_t today;
	uint32_t dsm_cycle_cells;
	uint32_t uncommitted_files;
	uint32_t total_commits;
	uint32_t total_symbols;
	uint32_t total_include_edges;
	uint32_t cycle_count;
	uint32_t cyclic_files;
	uint32_t repos_total;
	uint32_t repos_with_history;
	int32_t worst_file; // -1 for none
	float avg_health;
	float line_weighted_health;
	float hotspot_health;
	uint32_t category_counts[RT_CODE_COUNT];
	bool predominantly_polyglot;
	uint8_t reserved[7];
} rt_explore_head;

// ---- The request -------------------------------------------------------------------------------------------------------

typedef struct rt_explore_file_snap
{
	dd_string path; // absolute
	dd_string rel_path;
	dd_string name;
	uint64_t bytes;
	int64_t modified; // sys's time unit, zero for none
} rt_explore_file_snap;

// A path git reports changed in a repository: from the repository's top, with '/'.
typedef struct rt_explore_status_snap
{
	dd_string path;
	uint32_t code;
	int32_t added; // -1 where git counted none
	int32_t removed;
} rt_explore_status_snap;

typedef struct rt_explore_target_snap
{
	dd_string name;
	dd_string type; // EXECUTABLE, STATIC_LIBRARY, ...
} rt_explore_target_snap;

typedef struct rt_explore_repo_snap
{
	dd_string path;
	dd_string name;
	dd_string branch;
	bool git;
	bool status_known;
	uint32_t changes; // files changed and untracked, as the status counted them
	const rt_explore_status_snap* status;
	size_t status_count;
	const rt_git_repo_info* history; // in the request's histories block; null for none
	const rt_explore_target_snap* targets;
	size_t target_count;
} rt_explore_repo_snap;

// What the review found changed since the checkpoint (or HEAD).
typedef struct rt_explore_review_snap
{
	dd_string path;
	int32_t added;
	int32_t removed;
	int32_t complexity_delta;
	uint16_t findings;
	uint8_t worst;
} rt_explore_review_snap;

typedef struct rt_explore_symbols_snap
{
	dd_string path;
	dd_view_string names;
} rt_explore_symbols_snap;

// The snapshot the builder reads (build_request). Nothing in it is live state.
typedef struct rt_explore_request
{
	dd_string root_path;
	dd_string root_name;
	dd_string active_file;
	uint32_t today; // zero for the clock's day
	const rt_explore_file_snap* files;
	size_t file_count;
	const rt_explore_repo_snap* repos;
	size_t repo_count;
	const dd_block* histories; // the RGIT block the repositories' histories lie in; may be null
	const dd_block* index;     // the symbol index; may be null
	const rt_explore_review_snap* reviews;
	size_t review_count;
	bool review_known; // the review was read: its changes are what the Changes lens shows, not git's working tree
	dd_view_string reviewed_paths;
	const rt_explore_symbols_snap* symbols_by_path;
	size_t symbols_count;
} rt_explore_request;

// Builds the model of req into one block from rt_alloc(), with scratch for the work.
dd_status rt_explore_model_build(const rt_explore_request* req, dd_arena* scratch, const dd_block** out);

// ---- Reading a model ---------------------------------------------------------------------------------------------------

// The model's header, or null unless model is a model block.
const rt_explore_head* rt_explore_head_of(const dd_block* model);
dd_string rt_explore_text(const dd_block* model, dd_ref ref);

const rt_explore_file* rt_explore_files(const dd_block* model, size_t* count);
const rt_explore_node* rt_explore_tree(const dd_block* model, size_t* count);
const rt_explore_dep_node* rt_explore_graph_nodes(const dd_block* model, rt_explore_graph_id graph, size_t* count);
const rt_explore_edge* rt_explore_graph_edges(const dd_block* model, rt_explore_graph_id graph, size_t* count);
const rt_explore_dep_node* rt_explore_dsm_nodes(const dd_block* model, size_t* count);
const uint8_t* rt_explore_dsm_cells(const dd_block* model, size_t* count);
const rt_explore_hotspot* rt_explore_hotspots(const dd_block* model, size_t* count);
const rt_explore_day* rt_explore_days(const dd_block* model, size_t* count);
const uint32_t* rt_explore_day_files(const dd_block* model, const rt_explore_day* day, size_t* count);
const rt_explore_commit* rt_explore_day_commits(const dd_block* model, const rt_explore_day* day, size_t* count);
const uint32_t* rt_explore_file_days(const dd_block* model, uint32_t file, size_t* count);
const rt_explore_burst* rt_explore_bursts(const dd_block* model, size_t* count);
const uint32_t* rt_explore_uncommitted(const dd_block* model, size_t* count);
const rt_explore_cycle* rt_explore_cycles(const dd_block* model, size_t* count);
const uint32_t* rt_explore_cycle_files(const dd_block* model, const rt_explore_cycle* cycle, size_t* count);
const rt_explore_couple* rt_explore_couples(const dd_block* model, size_t* count);
const rt_explore_edge* rt_explore_raw_edges(const dd_block* model, size_t* count);
const rt_explore_repo* rt_explore_repos(const dd_block* model, size_t* count);
const rt_explore_item* rt_explore_items(const dd_block* model, size_t* count);
const dd_ref* rt_explore_item_symbols(const dd_block* model, const rt_explore_item* item, size_t* count);
const uint32_t* rt_explore_blast_files(const dd_block* model, size_t* count);
const uint32_t* rt_explore_missing_twin_files(const dd_block* model, size_t* count);
const dd_ref* rt_explore_temporal_warnings(const dd_block* model, size_t* count);

// The file whose absolute path is path, either separator and any case; false when the model has none.
bool rt_explore_find_file(const dd_block* model, dd_string path, uint32_t* file);

// ---- Over a model ------------------------------------------------------------------------------------------------------

typedef struct rt_explore_rect
{
	int32_t left;
	int32_t top;
	int32_t right;
	int32_t bottom;
} rt_explore_rect;

// A tile of the treemap (treemap_tile).
typedef struct rt_explore_tile
{
	rt_explore_rect rect;
	uint32_t node;
	int32_t file_id; // -1 for a folder drawn whole
	bool is_group_header;
} rt_explore_tile;

typedef struct rt_explore_tiles
{
	const rt_explore_tile* p;
	size_t len;
} rt_explore_tiles;

// Lays out the subtree of root squarified in bounds, culling tiles under min_tile pixels (layout_treemap), into arena.
dd_status rt_explore_layout_treemap(const dd_block* model, uint32_t root, rt_explore_rect bounds, int32_t header_h,
                                    int32_t min_tile, dd_arena* arena, rt_explore_tiles* out);

// The files of the subtree of node (collect_subtree_files), into arena.
dd_status rt_explore_subtree_files(const dd_block* model, uint32_t node, dd_arena* arena, dd_view_u32* out);

// A repeated block of four normalised lines: its two places, 1-based, and the line it starts with.
typedef struct rt_explore_duplicate
{
	uint32_t line_a;
	uint32_t line_b;
	dd_string snippet;
} rt_explore_duplicate;

typedef struct rt_explore_duplicates
{
	const rt_explore_duplicate* p;
	size_t len;
	uint16_t total; // every repeat found, max_results or not
} rt_explore_duplicates;

// The repeated four-line blocks of the file at path (find_duplicate_blocks), at most max_results of them, in arena.
dd_status rt_explore_find_duplicates(dd_string path, size_t max_results, dd_arena* arena, rt_explore_duplicates* out);

// The number of repeated four-line blocks in the file at path (count_duplicate_blocks).
uint16_t rt_explore_count_duplicates(dd_string path);

// The parts of a file's Code Health (health_breakdown): the penalties it lost, and what is left.
typedef struct rt_explore_health
{
	float score;
	float complexity;
	float nesting;
	float size;
	float coupling;
	float cycle;
	float duplication;
} rt_explore_health;

rt_explore_health rt_explore_health_of(const rt_explore_file* file);

#endif
