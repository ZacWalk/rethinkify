// explore_model.h — Off-thread model for Explore mode (F4): flat file table, squarified treemap arena,
// dependency/include/CMake graphs, size x churn hotspots, and unified multi-repo code timeline with
// O(1) cross-highlighting (linked brushing) between space and time for very large C++ codebases.
#pragma once

#include "cmake_project.h"
#include "code_model.h"
#include "cpp_index.h"
#include "git_history.h"
#include "workspace.h"

namespace explore
{
	enum class lens : uint8_t
	{
		map = 0,
		changes,
		dependencies,
		hotspots,
		trends,
	};

	enum class color_mode : uint8_t
	{
		language = 0,
		heat,
		health,
		git,
		findings,
	};

	enum class dep_scope : uint8_t
	{
		includes = 0,
		active_file,
		repos,
		targets,
		dsm,
	};

	struct duplicate_block_location
	{
		uint32_t line_a = 0; // 1-based
		uint32_t line_b = 0; // 1-based
		std::string snippet;
	};

	struct health_breakdown
	{
		float score = 10.0f;
		float complexity = 0.0f;
		float nesting = 0.0f;
		float size = 0.0f;
		float coupling = 0.0f;
		float cycle = 0.0f;
		float duplication = 0.0f;
	};

	struct file_record
	{
		core::file_path path;
		std::string rel_path; // workspace-relative, '/' separated
		std::string name;
		std::string worst_fn_name;
		uint32_t worst_fn_line = 0; // 1-based
		int16_t repo_index = -1;
		code::category cat = code::category::other;
		uint64_t bytes = 0;
		uint32_t symbols = 0;
		uint16_t max_complexity = 0;   // worst function Cognitive Complexity in this file
		uint32_t total_complexity = 0; // sum of function Cognitive Complexity in this file
		uint8_t max_nesting = 0;       // deepest control-flow nesting depth
		uint32_t in_degree = 0;        // afferent coupling Ca (files importing this file)
		uint32_t out_degree = 0;       // efferent coupling Ce (files this file imports)
		float instability = 0.0f;      // Martin I = Ce / (Ca + Ce)
		float health_score = 10.0f;    // composite Code Health [1.0..10.0]
		uint32_t sum_of_coupling = 0;  // git temporal co-change weight
		uint16_t duplicate_blocks = 0; // repeated normalized 4-line blocks (computed on changed files)
		uint32_t modified_day = 0;
		char git_code = 0; // 0 = clean, else M/A/D/R/U/!
		int git_added = 0;
		int git_removed = 0;
		uint32_t commits = 0;
		uint32_t recent_commits_90d = 0;
		int64_t churn_lines = 0;
		uint32_t last_commit_day = 0;
		uint16_t findings = 0;        // review findings on its change since the checkpoint
		uint8_t worst_finding = 0;    // review::level of the most severe, when findings > 0
		int16_t complexity_delta = 0; // what its change since the checkpoint did to its functions' complexity
		int review_added = 0;         // lines its change since the checkpoint added and removed
		int review_removed = 0;
		bool in_review = false;       // changed since the checkpoint (or HEAD)
		bool in_cycle = false;        // Tarjan SCC cycle member
		bool is_blast_radius = false; // untouched file directly importing a changed file
		bool is_missing_twin = false; // untouched test or strong temporal-coupling twin of a changed file
		bool is_reviewed = false;     // marked reviewed in current session
		bool is_test = false;         // test/spec file
		bool is_generated = false;    // generated/vendored/third-party file
	};

	struct treemap_node
	{
		int32_t parent = -1;
		uint32_t first_child = 0;
		uint32_t child_count = 0;
		int32_t file_id = -1; // >= 0 for leaf file, -1 for folder/repo/root
		int16_t repo_index = -1;
		std::string name;
		std::string rel_path;
		uint64_t weight = 0;
		uint32_t file_count = 0;
		uint32_t symbol_count = 0;
		uint32_t commits = 0;
		int64_t churn_lines = 0;
		uint32_t dirty_files = 0;
		uint32_t findings = 0;
		uint8_t worst_finding = 0;
		uint32_t blast_files = 0;
		uint32_t missing_twin_files = 0;
		uint32_t cycle_files = 0;
		float avg_health = 10.0f;
		code::category dominant_cat = code::category::other;
	};

	struct treemap_tile
	{
		uint32_t node_index = 0;
		int32_t file_id = -1; // -1 when rendered as an aggregated folder tile
		core::recti rect;
		bool is_group_header = false;
	};

	struct dep_node
	{
		std::string label;
		std::string subtitle;
		int32_t file_id = -1; // >= 0 for file include nodes
		int16_t repo_index = -1;
		code::category cat = code::category::other;
		uint32_t in_degree = 0;
		uint32_t out_degree = 0;
		uint32_t commits = 0;
		float instability = 0.0f;
		float health_score = 10.0f;
		bool dirty = false;
		bool in_cycle = false;
		uint8_t change_role =
			0;             // 0=normal, 1=changed_core, 2=changed_impl, 3=blast_radius, 4=missing_twin, 5=test_updated
		uint8_t layer = 1; // 0 = foundational (high fan-in), 1 = middle, 2 = leaf/entry
	};

	struct dep_edge
	{
		uint32_t from = 0; // dependent / includer
		uint32_t to = 0;   // dependency / included
		bool in_cycle = false;
	};

	struct dep_graph
	{
		std::vector<dep_node> nodes;
		std::vector<dep_edge> edges;
	};

	// Compact Dependency Structure Matrix (DSM) over the top connected files/modules:
	// cells below the diagonal (row > col) are clean layered dependencies; cells above (row < col) are cycles/violations.
	struct dsm_data
	{
		std::vector<dep_node> nodes;
		std::vector<uint8_t> cells; // N*N: 0=none, 1=clean dep, 2=cycle/upward violation
		uint32_t cycle_cells = 0;
	};

	struct cycle_group
	{
		std::vector<uint32_t> file_ids; // members of one Tarjan SCC with size >= 2
	};

	struct temporal_pair
	{
		uint32_t file_a = 0;
		uint32_t file_b = 0;
		uint16_t shared_commits = 0;
		float strength = 0.0f;
		bool cross_folder = false;
	};

	struct change_review_item
	{
		uint32_t file_id = 0;
		uint8_t role = 1; // 0=Core/Interface, 1=Logic/Impl, 2=Test, 3=Config/Docs
		int32_t added = 0;
		int32_t removed = 0;
		uint16_t max_complexity = 0;
		int16_t complexity_delta = 0; // since the checkpoint (or HEAD)
		uint16_t findings = 0;
		uint8_t worst_finding = 0;
		uint8_t max_nesting = 0;
		float health_score = 10.0f;
		uint32_t blast_radius_count = 0;
		uint16_t duplicate_blocks = 0;
		bool in_cycle = false;
		bool has_updated_test = false;
		bool missing_test = false;
		bool reviewed = false;
		double priority_score = 0.0;
		std::string missing_test_name;
		std::vector<std::string> changed_symbols;
	};

	struct change_briefing
	{
		std::vector<change_review_item> items; // sorted in review priority order (highest risk/impact first)
		std::vector<uint32_t> blast_radius_files;
		std::vector<uint32_t> missing_twin_files;
		std::vector<std::string> cycle_descriptions;
		std::vector<std::string> temporal_warnings;
		dep_graph impact_graph; // 3-column causal view: Changed Core -> Changed Logic -> Untouched Callers & Tests
		uint32_t total_changed_files = 0;
		uint32_t reviewed_files = 0;
		uint32_t total_changed_functions = 0;
		int64_t total_added = 0;
		int64_t total_removed = 0;
		int32_t net_complexity_delta = 0;
		uint32_t changed_in_cycles = 0;
		uint32_t total_duplicate_blocks = 0;
		uint32_t missing_test_count = 0;
	};

	struct hotspot_point
	{
		uint32_t file_id = 0;
		float x_norm = 0.0f; // log-normalised size/complexity [0..1]
		float y_norm = 0.0f; // log-normalised churn/activity [0..1]
		double score = 0.0;
	};

	struct timeline_commit_ref
	{
		int16_t repo_index = -1;
		std::string repo_name;
		std::string hash;
		std::string author;
		std::string subject;
		int32_t added = 0;
		int32_t removed = 0;
		uint32_t files_touched = 0;
	};

	struct timeline_day
	{
		uint32_t day = 0;
		uint32_t commits = 0;
		int64_t added = 0;
		int64_t removed = 0;
		bool from_git = false;
		std::vector<uint32_t> file_ids; // unique files touched on this day
		std::vector<timeline_commit_ref> commit_refs;
		std::array<uint32_t, code::category_count> category_touches{};
	};

	struct timeline_burst
	{
		uint32_t first_day = 0;
		uint32_t last_day = 0;
		uint32_t commits = 0;
		uint32_t files_touched = 0;
		int64_t added = 0;
		int64_t removed = 0;
		std::string label;
		std::string repo_name;
		int16_t repo_index = -1;
		std::string oldest_hash;
		std::string newest_hash;
	};

	// Immutable snapshot passed to the background builder (never references live UI state).
	struct build_request
	{
		core::file_path root_path;
		std::string root_name;
		core::file_path active_file;
		struct file_snap
		{
			core::file_path path;
			std::string rel_path;
			std::string name;
			uint64_t bytes = 0;
			uint64_t modified_time = 0;
		};
		std::vector<file_snap> files;
		struct repo_snap
		{
			core::file_path path;
			std::string name;
			bool git = false;
			git::status status;
			bool status_known = false;
			std::shared_ptr<const git::repo_history> history;
			std::vector<cmake::target_info> targets;
			std::vector<core::file_path> include_dirs;
		};
		std::vector<repo_snap> repos;
		std::shared_ptr<const cpp::index> cpp_index;
		// What the review found changed since the checkpoint (or HEAD), by forward-slash path
		struct review_snap
		{
			std::string path;
			int added = 0;
			int removed = 0;
			int complexity_delta = 0;
			uint16_t findings = 0;
			uint8_t worst = 0;
		};
		std::vector<review_snap> review_changes;
		// The review has been read: its changes are what the Changes lens shows, rather than git's working tree
		bool review_known = false;
		std::unordered_set<std::string, core::ihash, core::ieq> reviewed_paths;
		std::unordered_map<std::string, std::vector<std::string>, core::ihash, core::ieq> changed_symbols_by_path;
		uint32_t today = 0;
	};

	struct model
	{
		core::file_path root_path;
		std::string root_name;
		uint32_t today = 0;

		std::vector<file_record> files;
		std::unordered_map<std::string, uint32_t, core::ihash, core::ieq> path_to_file;

		std::vector<treemap_node> tree; // tree[0] is workspace root
		dep_graph includes_graph;
		dep_graph active_file_graph;
		dep_graph repos_graph;
		dep_graph targets_graph;
		dsm_data dsm;
		change_briefing changes; // changed since the checkpoint, or the working tree before one
		std::vector<hotspot_point> hotspots;

		// Unified timeline, newest day first
		std::vector<timeline_day> days;
		std::vector<timeline_burst> bursts;
		uint32_t uncommitted_files = 0;
		int64_t uncommitted_added = 0;
		int64_t uncommitted_removed = 0;
		std::vector<uint32_t> uncommitted_file_ids;

		// Reverse brushing index: file_id -> sorted list of days that touched it (descending)
		std::vector<std::vector<uint32_t>> file_days;

		uint64_t max_file_bytes = 1;
		int64_t max_file_churn = 1;
		int64_t max_day_churn = 1;
		uint32_t total_commits = 0;
		uint32_t total_symbols = 0;
		uint32_t total_include_edges = 0;

		// Workspace architectural health metrics (Tarjan SCC cycles, Lakos NCCD, Code Health 1..10)
		double nccd = 1.0;
		uint32_t cycle_count = 0;
		uint32_t cyclic_files = 0;
		float avg_health = 10.0f;
		std::vector<cycle_group> cycles;
		std::vector<temporal_pair> temporal_couples;
		std::vector<std::pair<uint32_t, uint32_t>> raw_edges; // deduplicated file_id -> imported file_id
		// Workspace Code Health three ways: the mean over code files, weighted by size, weighted by recent churn, and
		// the worst file - an average alone hides the few files that matter
		float line_weighted_health = 10.0f;
		float hotspot_health = 10.0f;
		int32_t worst_file = -1;

		std::vector<core::file_path> repo_paths;
		std::vector<std::string> repo_names;
		uint32_t repos_total = 0;
		uint32_t repos_with_history = 0;
		bool predominantly_polyglot = false;
		std::array<uint32_t, code::category_count> category_counts{};

		[[nodiscard]] const dep_graph& graph_for(dep_scope scope) const noexcept
		{
			if (scope == dep_scope::repos) return repos_graph;
			if (scope == dep_scope::targets) return targets_graph;
			if (scope == dep_scope::active_file) return active_file_graph;
			return includes_graph;
		}
	};

	using model_ptr = std::shared_ptr<const model>;

	// Builds the complete Explore model off the UI thread.
	[[nodiscard]] model_ptr build_model(const build_request& req);

	// Fast squarified treemap layout with detail culling (min_tile_px keeps 100k-file repos < 1 ms).
	[[nodiscard]] std::vector<treemap_tile> layout_treemap(const model& m, uint32_t root_node, core::recti bounds,
	                                                       int header_height = 18, int min_tile_px = 4);

	// Collects all file_ids inside a treemap subtree into a bitmask for O(1) linked brushing.
	void collect_subtree_files(const model& m, uint32_t node_index, std::vector<uint32_t>& out);

	// Fast 4-line normalized duplicate-block count & exact line-pair locations for per-file inspection.
	[[nodiscard]] uint16_t count_duplicate_blocks(const core::file_path& path);
	[[nodiscard]] std::vector<duplicate_block_location> find_duplicate_blocks(const core::file_path& path,
	                                                                          size_t max_results = 20);
	[[nodiscard]] health_breakdown compute_health_breakdown(const file_record& f) noexcept;
}
