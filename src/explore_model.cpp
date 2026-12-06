// explore_model.cpp — Off-thread Explore model builder and detail-culled squarified treemap layout.

#include "pch.h"
#include "explore_model.h"
#include "cpp_refs.h"
#include "json.h"

namespace explore
{
	namespace
	{
		std::string norm_path(std::string_view p)
		{
			std::string out(p);
			std::ranges::replace(out, '\\', '/');
			return out;
		}

		std::string read_small_file(const core::file_path& path)
		{
			const auto f = platform::open_file(path, platform::file_open_mode::read);
			if (!f) return {};
			const auto sz = f->size();
			if (sz == 0 || sz > 512 * 1024) return {};
			std::string s(sz, '\0');
			uint32_t got = 0;
			while (got < sz)
			{
				const auto n = f->read(reinterpret_cast<uint8_t*>(s.data()) + got, sz - got);
				if (n == 0) break;
				got += static_cast<uint32_t>(n);
			}
			s.resize(got);
			return s;
		}

		std::string graph_file_label(const file_record& f)
		{
			// Disambiguate generic entry/module filenames (mod.rs, lib.rs, main.rs, __init__.py, index.ts)
			// using their enclosing module or crate directory (skipping plain "src").
			const bool generic_name = core::icmp(f.name, "mod.rs") == 0 || core::icmp(f.name, "lib.rs") == 0 ||
			                          core::icmp(f.name, "main.rs") == 0 || core::icmp(f.name, "__init__.py") == 0 ||
			                          core::icmp(f.name, "index.ts") == 0 || core::icmp(f.name, "index.js") == 0;
			if (!generic_name) return f.name;
			const auto s1 = f.rel_path.rfind('/');
			if (s1 == std::string::npos || s1 == 0) return f.name;
			auto s0 = f.rel_path.rfind('/', s1 - 1);
			auto dir = s0 == std::string::npos ? std::string_view(f.rel_path).substr(0, s1)
			                                   : std::string_view(f.rel_path).substr(s0 + 1, s1 - s0 - 1);
			if (core::icmp(dir, "src") == 0 && s0 != std::string::npos && s0 > 0)
			{
				const auto s_prev = f.rel_path.rfind('/', s0 - 1);
				dir = s_prev == std::string::npos ? std::string_view(f.rel_path).substr(0, s0)
				                                  : std::string_view(f.rel_path).substr(s_prev + 1, s0 - s_prev - 1);
			}
			return dir.empty() ? f.name : std::format("{}/{}", dir, f.name);
		}

		// Builds the compact treemap arena from flat files sorted by rel_path.
		void build_treemap_arena(model& m)
		{
			m.tree.clear();
			treemap_node root;
			root.parent = -1;
			root.name = m.root_name.empty() ? "Workspace" : m.root_name;
			m.tree.push_back(std::move(root));

			// Build intermediate child maps by folder path, then flatten into contiguous child spans.
			struct temp_node
			{
				std::string name;
				std::string rel_path;
				int32_t file_id = -1;
				std::vector<uint32_t> children;
				std::unordered_map<std::string, uint32_t, core::ihash, core::ieq> subdirs;
			};

			std::vector<temp_node> temp;
			temp.reserve(m.files.size() + 128);
			temp.push_back({m.root_name.empty() ? "Workspace" : m.root_name, {}, -1, {}, {}});

			for (uint32_t fid = 0; fid < static_cast<uint32_t>(m.files.size()); ++fid)
			{
				const auto& f = m.files[fid];
				uint32_t cur = 0;
				size_t pos = 0;
				std::string accum;
				while (true)
				{
					const auto slash = f.rel_path.find('/', pos);
					if (slash == std::string::npos) break;
					const auto part = f.rel_path.substr(pos, slash - pos);
					pos = slash + 1;
					if (part.empty()) continue;
					accum = accum.empty() ? part : accum + "/" + part;
					auto& subs = temp[cur].subdirs;
					if (const auto it = subs.find(part); it != subs.end()) cur = it->second;
					else
					{
						const auto nid = static_cast<uint32_t>(temp.size());
						temp.push_back({part, accum, -1, {}, {}});
						temp[cur].subdirs.emplace(part, nid);
						temp[cur].children.push_back(nid);
						cur = nid;
					}
				}
				const auto leaf_id = static_cast<uint32_t>(temp.size());
				temp.push_back({f.name, f.rel_path, static_cast<int32_t>(fid), {}, {}});
				temp[cur].children.push_back(leaf_id);
			}

			// Flatten BFS into m.tree so every node's children occupy [first_child .. first_child + child_count).
			m.tree.resize(temp.size());
			std::vector<uint32_t> old_to_new(temp.size(), 0);
			std::vector<uint32_t> order;
			order.reserve(temp.size());
			order.push_back(0);
			old_to_new[0] = 0;
			m.tree[0].parent = -1;
			m.tree[0].name = temp[0].name;
			m.tree[0].rel_path = temp[0].rel_path;
			m.tree[0].file_id = -1;

			uint32_t next_slot = 1;
			for (size_t qi = 0; qi < order.size(); ++qi)
			{
				const uint32_t old_idx = order[qi];
				const uint32_t new_idx = old_to_new[old_idx];
				const auto& src = temp[old_idx];
				m.tree[new_idx].first_child = next_slot;
				m.tree[new_idx].child_count = static_cast<uint32_t>(src.children.size());

				for (const uint32_t child_old : src.children)
				{
					const uint32_t child_new = next_slot++;
					old_to_new[child_old] = child_new;
					order.push_back(child_old);
					auto& dst = m.tree[child_new];
					dst.parent = static_cast<int32_t>(new_idx);
					dst.name = temp[child_old].name;
					dst.rel_path = temp[child_old].rel_path;
					dst.file_id = temp[child_old].file_id;
				}
			}

			const bool has_code_files =
				std::ranges::any_of(m.files, [](const file_record& f) { return code::is_code_category(f.cat); });

			// Bottom-up aggregation (reverse BFS order guarantees children before parents).
			for (int i = static_cast<int>(m.tree.size()) - 1; i >= 0; --i)
			{
				auto& node = m.tree[static_cast<size_t>(i)];
				if (node.file_id >= 0)
				{
					const auto& f = m.files[static_cast<size_t>(node.file_id)];
					// Code-first weighting: when a workspace holds real source code, cap non-code files (JSON/XML
					// dumps, lockfiles, fixtures, docs, binaries) at 16 KB so code always dominates the map.
					const uint64_t capped_bytes = has_code_files && !code::is_code_category(f.cat)
					                                  ? std::min<uint64_t>(f.bytes, 16384)
					                                  : f.bytes;
					node.weight = std::max<uint64_t>(256, capped_bytes);
					node.repo_index = f.repo_index;
					node.file_count = 1;
					node.symbol_count = f.symbols;
					node.commits = f.commits;
					node.churn_lines = f.churn_lines;
					node.dirty_files = f.git_code != 0 || f.in_review ? 1u : 0u;
					node.findings = f.findings;
					node.worst_finding = f.worst_finding;
					node.blast_files = f.is_blast_radius ? 1u : 0u;
					node.missing_twin_files = f.is_missing_twin ? 1u : 0u;
					node.cycle_files = f.in_cycle ? 1u : 0u;
					node.avg_health = f.health_score;
					node.dominant_cat = f.cat;
				}
				else
				{
					std::array<uint64_t, code::category_count> cat_weights{};
					int16_t uniform_repo = -2; // -2 unset, -1 mixed/none, >=0 single repo
					double health_sum = 0.0;
					uint64_t health_weight = 0;
					for (uint32_t k = 0; k < node.child_count; ++k)
					{
						const auto& ch = m.tree[node.first_child + k];
						node.weight += ch.weight;
						node.file_count += ch.file_count;
						node.symbol_count += ch.symbol_count;
						node.commits += ch.commits;
						node.churn_lines += ch.churn_lines;
						node.dirty_files += ch.dirty_files;
						node.findings += ch.findings;
						node.worst_finding = std::max(node.worst_finding, ch.worst_finding);
						node.blast_files += ch.blast_files;
						node.missing_twin_files += ch.missing_twin_files;
						node.cycle_files += ch.cycle_files;
						health_sum += static_cast<double>(ch.avg_health) * static_cast<double>(ch.weight);
						health_weight += ch.weight;
						cat_weights[static_cast<size_t>(ch.dominant_cat)] += ch.weight;
						if (ch.repo_index >= 0)
						{
							if (uniform_repo == -2) uniform_repo = ch.repo_index;
							else if (uniform_repo != ch.repo_index) uniform_repo = -1;
						}
					}
					node.avg_health = health_weight > 0
					                      ? static_cast<float>(health_sum / static_cast<double>(health_weight))
					                      : 10.0f;
					node.repo_index = uniform_repo >= 0 ? uniform_repo : int16_t{-1};
					uint64_t best_w = 0;
					for (size_t c = 0; c < code::category_count; ++c)
					{
						if (cat_weights[c] > best_w)
						{
							best_w = cat_weights[c];
							node.dominant_cat = static_cast<code::category>(c);
						}
					}
				}
			}
		}

		void build_repos_graph(model& m, const build_request& req)
		{
			std::unordered_map<std::string, uint32_t, core::ihash, core::ieq> repo_by_name;
			for (size_t i = 0; i < req.repos.size(); ++i)
			{
				const auto& r = req.repos[i];
				dep_node n;
				n.label = r.name;
				n.repo_index = static_cast<int16_t>(i);
				n.cat = code::category::build;
				n.dirty = r.status_known && r.status.changes() > 0;
				n.commits = r.history ? static_cast<uint32_t>(r.history->commits.size()) : 0u;
				n.subtitle = r.status_known && !r.status.branch.empty() ? r.status.branch : std::string{};
				repo_by_name.emplace(r.name, static_cast<uint32_t>(m.repos_graph.nodes.size()));
				m.repos_graph.nodes.push_back(std::move(n));
			}

			// Parse cmake/dd-dependencies.json, Cargo.toml and package.json inside each repo to discover live edges.
			for (size_t i = 0; i < req.repos.size(); ++i)
			{
				auto add_if_repo = [&](const std::string_view name)
				{
					if (const auto it = repo_by_name.find(name); it != repo_by_name.end() && it->second != i)
					{
						m.repos_graph.edges.push_back({static_cast<uint32_t>(i), it->second});
						return;
					}
					// Match depth-2 grouped repo names like "apps/libdesktop" by leaf name "libdesktop"
					for (size_t j = 0; j < req.repos.size(); ++j)
					{
						if (j == i) continue;
						const auto& rn = req.repos[j].name;
						const auto slash = rn.rfind('/');
						const auto leaf = slash == std::string::npos ? std::string_view(rn)
						                                             : std::string_view(rn).substr(slash + 1);
						if (core::icmp(leaf, name) == 0)
						{
							m.repos_graph.edges.push_back({static_cast<uint32_t>(i), static_cast<uint32_t>(j)});
							return;
						}
					}
				};

				const auto manifest = core::folder_path{req.repos[i].path.str()}.combine("cmake").combine_file(
					"dd-dependencies.json");
				if (const auto text = read_small_file(manifest); !text.empty())
				{
					const auto parsed = json::parse(text);
					if (parsed && parsed.root.is_object())
					{
						const auto& deps = parsed.root["dependencies"];
						if (deps.is_object())
						{
							for (const auto& mem : deps.members())
							{
								add_if_repo(mem.key);
								if (mem.val.is_object())
									if (const auto nm = mem.val["name"].text(); !nm.empty()) add_if_repo(nm);
							}
						}
						else if (deps.is_array())
						{
							for (const auto& el : deps.items())
								if (el.is_object())
									if (const auto nm = el["name"].text(); !nm.empty()) add_if_repo(nm);
						}
					}
				}

				const auto cargo = core::folder_path{req.repos[i].path.str()}.combine_file("Cargo.toml");
				if (const auto text = read_small_file(cargo); !text.empty())
				{
					m.repos_graph.nodes[i].cat = code::category::rust;
					bool in_deps = false;
					size_t pos = 0;
					while (pos < text.size())
					{
						auto end = text.find('\n', pos);
						if (end == std::string::npos) end = text.size();
						std::string_view ln(text.data() + pos, end - pos);
						pos = end + 1;
						while (!ln.empty() && (ln.front() == ' ' || ln.front() == '\t')) ln.remove_prefix(1);
						if (ln.empty() || ln.front() == '#') continue;
						if (ln.front() == '[')
						{
							in_deps = ln.starts_with("[dependencies") || ln.starts_with("[dev-dependencies") ||
							          ln.starts_with("[workspace.dependencies");
							continue;
						}
						if (in_deps)
						{
							const auto eq = ln.find('=');
							if (eq != std::string_view::npos)
							{
								auto key = ln.substr(0, eq);
								while (!key.empty() && (key.back() == ' ' || key.back() == '\t')) key.remove_suffix(1);
								add_if_repo(key);
							}
						}
					}
				}
			}

			// Deduplicate repo edges
			std::ranges::sort(m.repos_graph.edges, [](const dep_edge& a, const dep_edge& b)
			{ return a.from < b.from || (a.from == b.from && a.to < b.to); });
			m.repos_graph.edges.erase(
				std::unique(m.repos_graph.edges.begin(), m.repos_graph.edges.end(),
			                [](const dep_edge& a, const dep_edge& b) { return a.from == b.from && a.to == b.to; }),
				m.repos_graph.edges.end());

			for (const auto& e : m.repos_graph.edges)
			{
				++m.repos_graph.nodes[e.from].out_degree;
				++m.repos_graph.nodes[e.to].in_degree;
			}
			for (auto& n : m.repos_graph.nodes)
				n.layer = n.in_degree > n.out_degree ? 0u : (n.out_degree > 0 ? 2u : 1u);
		}

		void build_targets_graph(model& m, const build_request& req)
		{
			// Collect ALL build targets across CMake, Cargo.toml, and .csproj in mixed polyglot workspaces,
			// then rank by connectivity (and active-file repository) so the top 42 most central targets show cleanly.
			int16_t active_repo = -1;
			if (!req.active_file.is_empty())
			{
				if (const auto it = m.path_to_file.find(norm_path(req.active_file.str())); it != m.path_to_file.end())
					active_repo = m.files[it->second].repo_index;
			}

			std::vector<dep_node> all_nodes;
			std::vector<dep_edge> all_edges;
			std::unordered_map<std::string, uint32_t, core::ihash, core::ieq> proj_nodes;
			std::vector<std::pair<uint32_t, std::string>> manifest_refs;

			// 1. CMake File API targets
			for (size_t ri = 0; ri < req.repos.size(); ++ri)
			{
				const auto& r = req.repos[ri];
				if (r.targets.empty()) continue;
				uint32_t repo_node_idx = std::numeric_limits<uint32_t>::max();
				if (req.repos.size() > 1)
				{
					dep_node rn;
					rn.label = r.name;
					rn.subtitle = "CMake project";
					rn.repo_index = static_cast<int16_t>(ri);
					rn.cat = code::category::build;
					rn.layer = 0;
					repo_node_idx = static_cast<uint32_t>(all_nodes.size());
					all_nodes.push_back(std::move(rn));
				}

				for (const auto& t : r.targets)
				{
					dep_node tn;
					tn.label = t.name;
					tn.subtitle = t.type;
					tn.repo_index = static_cast<int16_t>(ri);
					tn.cat = t.is_executable() ? code::category::cpp_source : code::category::cpp_header;
					tn.layer = t.is_executable() ? 2u : 1u;
					const auto tid = static_cast<uint32_t>(all_nodes.size());
					all_nodes.push_back(std::move(tn));
					if (repo_node_idx != std::numeric_limits<uint32_t>::max())
						all_edges.push_back({tid, repo_node_idx});
				}
			}

			// 2. Cargo.toml crates and .csproj projects (always discovered alongside CMake!)
			for (uint32_t fid = 0; fid < static_cast<uint32_t>(m.files.size()); ++fid)
			{
				const auto& f = m.files[fid];
				const bool is_csproj = f.name.size() > 7 &&
				                       core::icmp(std::string_view(f.name).substr(f.name.size() - 7), ".csproj") == 0;
				const bool is_cargo = core::icmp(f.name, "Cargo.toml") == 0;
				if (!is_csproj && !is_cargo) continue;

				const auto text = read_small_file(f.path);
				if (text.empty()) continue;

				if (is_csproj)
				{
					const auto stem = f.name.substr(0, f.name.size() - 7);
					dep_node pn;
					pn.label = stem;
					pn.subtitle = f.rel_path;
					pn.file_id = static_cast<int32_t>(fid);
					pn.repo_index = f.repo_index;
					pn.cat = code::category::csharp;
					pn.layer = 1;
					const uint32_t nid = static_cast<uint32_t>(all_nodes.size());
					proj_nodes.emplace(stem, nid);
					all_nodes.push_back(std::move(pn));

					size_t pos = 0;
					while ((pos = text.find("ProjectReference", pos)) != std::string::npos)
					{
						const auto inc = text.find("Include=\"", pos);
						const auto end_tag = text.find('>', pos);
						if (inc != std::string::npos && (end_tag == std::string::npos || inc < end_tag))
						{
							const auto q1 = inc + 9;
							const auto q2 = text.find('"', q1);
							if (q2 != std::string::npos)
							{
								auto ref = text.substr(q1, q2 - q1);
								const auto sl = ref.find_last_of("\\/");
								if (sl != std::string::npos) ref = ref.substr(sl + 1);
								if (ref.size() > 7 &&
								    core::icmp(std::string_view(ref).substr(ref.size() - 7), ".csproj") == 0)
									ref.resize(ref.size() - 7);
								if (!ref.empty()) manifest_refs.emplace_back(nid, std::move(ref));
							}
						}
						pos += 16;
					}
				}
				else if (is_cargo)
				{
					std::string crate_name;
					bool in_pkg = false;
					bool in_deps = false;
					std::vector<std::string> deps;
					size_t pos = 0;
					while (pos < text.size())
					{
						auto end = text.find('\n', pos);
						if (end == std::string::npos) end = text.size();
						std::string_view ln(text.data() + pos, end - pos);
						pos = end + 1;
						while (!ln.empty() && (ln.front() == ' ' || ln.front() == '\t')) ln.remove_prefix(1);
						if (ln.empty() || ln.front() == '#') continue;
						if (ln.front() == '[')
						{
							in_pkg = ln.starts_with("[package]");
							in_deps = ln.starts_with("[dependencies") || ln.starts_with("[dev-dependencies");
							continue;
						}
						if (in_pkg && ln.starts_with("name"))
						{
							const auto q1 = ln.find('"');
							const auto q2 = q1 == std::string_view::npos ? q1 : ln.find('"', q1 + 1);
							if (q2 != std::string_view::npos) crate_name = std::string(ln.substr(q1 + 1, q2 - q1 - 1));
						}
						else if (in_deps)
						{
							const auto eq = ln.find('=');
							if (eq != std::string_view::npos)
							{
								auto key = ln.substr(0, eq);
								while (!key.empty() && (key.back() == ' ' || key.back() == '\t')) key.remove_suffix(1);
								if (!key.empty()) deps.emplace_back(key);
							}
						}
					}
					if (!crate_name.empty())
					{
						dep_node cn;
						cn.label = crate_name;
						cn.subtitle = f.rel_path;
						cn.file_id = static_cast<int32_t>(fid);
						cn.repo_index = f.repo_index;
						cn.cat = code::category::rust;
						cn.layer = 1;
						const uint32_t nid = static_cast<uint32_t>(all_nodes.size());
						proj_nodes.emplace(crate_name, nid);
						all_nodes.push_back(std::move(cn));
						for (auto& d : deps) manifest_refs.emplace_back(nid, std::move(d));
					}
				}
			}

			for (const auto& [from, ref] : manifest_refs)
				if (const auto it = proj_nodes.find(ref); it != proj_nodes.end() && it->second != from)
					all_edges.push_back({from, it->second});

			if (all_nodes.empty()) return;

			std::ranges::sort(all_edges, [](const dep_edge& a, const dep_edge& b)
			{ return a.from < b.from || (a.from == b.from && a.to < b.to); });
			all_edges.erase(std::unique(all_edges.begin(), all_edges.end(), [](const dep_edge& a, const dep_edge& b)
			{ return a.from == b.from && a.to == b.to; }),
			                all_edges.end());

			for (const auto& e : all_edges)
			{
				++all_nodes[e.from].out_degree;
				++all_nodes[e.to].in_degree;
			}
			for (auto& n : all_nodes) n.layer = n.in_degree > n.out_degree ? 0u : (n.out_degree > 0 ? 2u : 1u);

			// Keep top 42 most connected targets (with a gentle boost for the active repository).
			constexpr size_t max_targets = 42;
			std::vector<uint32_t> order(all_nodes.size());
			std::iota(order.begin(), order.end(), 0u);
			if (order.size() > max_targets)
			{
				auto score = [&](const uint32_t idx) -> int64_t
				{
					const auto& n = all_nodes[idx];
					const int64_t repo_boost = active_repo >= 0 && n.repo_index == active_repo ? 20 : 0;
					return static_cast<int64_t>(n.in_degree) * 4 + static_cast<int64_t>(n.out_degree) * 2 + repo_boost;
				};
				std::ranges::partial_sort(order, order.begin() + max_targets,
				                          [&](const uint32_t a, const uint32_t b) { return score(a) > score(b); });
				order.resize(max_targets);
			}

			std::vector<int32_t> remap(all_nodes.size(), -1);
			m.targets_graph.nodes.reserve(order.size());
			for (const uint32_t old_idx : order)
			{
				remap[old_idx] = static_cast<int32_t>(m.targets_graph.nodes.size());
				m.targets_graph.nodes.push_back(std::move(all_nodes[old_idx]));
			}
			for (const auto& e : all_edges)
			{
				if (remap[e.from] >= 0 && remap[e.to] >= 0)
					m.targets_graph.edges.push_back(
						{static_cast<uint32_t>(remap[e.from]), static_cast<uint32_t>(remap[e.to])});
			}
		}

		// Iterative Tarjan Strongly Connected Components (O(V + E), zero recursion overflow on 34k+ files).
		struct scc_result
		{
			std::vector<int32_t> comp_id; // -1 if unvisited, else SCC id
			std::vector<uint32_t> comp_size;
			uint32_t cycle_count = 0;  // SCCs with size >= 2
			uint32_t cyclic_nodes = 0; // nodes belonging to a cycle
		};

		scc_result compute_tarjan_scc(const size_t n, const std::span<const std::pair<uint32_t, uint32_t>> edges)
		{
			scc_result res;
			res.comp_id.assign(n, -1);
			if (n == 0 || edges.empty()) return res;

			std::vector<uint32_t> head(n + 1, 0);
			for (const auto& [u, v] : edges)
				if (u < n && v < n && u != v) ++head[u + 1];
			for (size_t i = 1; i <= n; ++i) head[i] += head[i - 1];
			std::vector<uint32_t> adj(head[n]);
			std::vector<uint32_t> cur = head;
			for (const auto& [u, v] : edges)
				if (u < n && v < n && u != v) adj[cur[u]++] = v;

			std::vector<int32_t> disc(n, -1);
			std::vector<int32_t> low(n, 0);
			std::vector<uint8_t> on_stack(n, 0);
			std::vector<uint32_t> tarjan_stack;
			tarjan_stack.reserve(std::min<size_t>(n, 1024));

			struct frame
			{
				uint32_t u = 0;
				uint32_t ei = 0;
			};
			std::vector<frame> call_stack;
			call_stack.reserve(256);
			int32_t timer = 0;

			for (uint32_t root = 0; root < static_cast<uint32_t>(n); ++root)
			{
				if (disc[root] != -1 || head[root] == head[root + 1]) continue;
				disc[root] = low[root] = timer++;
				tarjan_stack.push_back(root);
				on_stack[root] = 1;
				call_stack.push_back({root, head[root]});

				while (!call_stack.empty())
				{
					auto& fr = call_stack.back();
					if (fr.ei < head[fr.u + 1])
					{
						const uint32_t v = adj[fr.ei++];
						if (disc[v] == -1)
						{
							disc[v] = low[v] = timer++;
							tarjan_stack.push_back(v);
							on_stack[v] = 1;
							call_stack.push_back({v, head[v]});
						}
						else if (on_stack[v])
						{
							low[fr.u] = std::min(low[fr.u], disc[v]);
						}
					}
					else
					{
						const uint32_t u = fr.u;
						call_stack.pop_back();
						if (!call_stack.empty()) low[call_stack.back().u] = std::min(low[call_stack.back().u], low[u]);

						if (low[u] == disc[u])
						{
							const int32_t cid = static_cast<int32_t>(res.comp_size.size());
							uint32_t sz = 0;
							for (;;)
							{
								const uint32_t w = tarjan_stack.back();
								tarjan_stack.pop_back();
								on_stack[w] = 0;
								res.comp_id[w] = cid;
								++sz;
								if (w == u) break;
							}
							res.comp_size.push_back(sz);
							if (sz >= 2)
							{
								++res.cycle_count;
								res.cyclic_nodes += sz;
							}
						}
					}
				}
			}
			return res;
		}

		void mark_graph_cycles(dep_graph& g)
		{
			if (g.nodes.size() < 2 || g.edges.empty()) return;
			std::vector<std::pair<uint32_t, uint32_t>> pairs;
			pairs.reserve(g.edges.size());
			for (const auto& e : g.edges) pairs.emplace_back(e.from, e.to);
			const auto scc = compute_tarjan_scc(g.nodes.size(), pairs);
			for (size_t i = 0; i < g.nodes.size(); ++i)
			{
				const int32_t c = scc.comp_id[i];
				if (c >= 0 && scc.comp_size[static_cast<size_t>(c)] >= 2) g.nodes[i].in_cycle = true;
			}
			for (auto& e : g.edges)
			{
				if (e.from < g.nodes.size() && e.to < g.nodes.size())
				{
					const int32_t cu = scc.comp_id[e.from];
					const int32_t cv = scc.comp_id[e.to];
					e.in_cycle = cu >= 0 && cu == cv && scc.comp_size[static_cast<size_t>(cu)] >= 2;
				}
			}
		}

		// John Lakos Normalized Cumulative Component Dependency (NCCD) over connected files:
		// ~1.0 = clean balanced acyclic layering; > 1.5..2.0 = tangled / cyclic architecture.
		double compute_lakos_nccd(const size_t n, const std::span<const std::pair<uint32_t, uint32_t>> edges,
		                          const std::vector<uint32_t>& in_deg, const std::vector<uint32_t>& out_deg)
		{
			std::vector<uint32_t> active;
			active.reserve(n);
			for (uint32_t i = 0; i < static_cast<uint32_t>(n); ++i)
				if (in_deg[i] + out_deg[i] > 0) active.push_back(i);
			if (active.size() < 2) return 1.0;

			std::vector<uint32_t> head(n + 1, 0);
			for (const auto& [u, v] : edges)
				if (u < n && v < n && u != v) ++head[u + 1];
			for (size_t i = 1; i <= n; ++i) head[i] += head[i - 1];
			std::vector<uint32_t> adj(head[n]);
			std::vector<uint32_t> cur = head;
			for (const auto& [u, v] : edges)
				if (u < n && v < n && u != v) adj[cur[u]++] = v;

			// Exact over all connected files up to 1,200; uniform deterministic stride sample above that
			// (avoiding high-degree bias!) so even 34k-file mega-workspaces finish in < 3 ms.
			std::vector<uint32_t> roots;
			if (active.size() <= 1200)
			{
				roots = active;
			}
			else
			{
				roots.reserve(600);
				for (size_t i = 0; i < 600; ++i) roots.push_back(active[(i * active.size()) / 600]);
			}

			std::vector<uint32_t> stamp(n, 0);
			std::vector<uint32_t> queue;
			queue.reserve(256);
			uint32_t cur_stamp = 0;
			uint64_t total_deps = 0;

			for (const uint32_t r : roots)
			{
				++cur_stamp;
				queue.clear();
				queue.push_back(r);
				stamp[r] = cur_stamp;
				size_t qi = 0;
				while (qi < queue.size() && queue.size() < 512)
				{
					const uint32_t u = queue[qi++];
					for (uint32_t ei = head[u]; ei < head[u + 1]; ++ei)
					{
						const uint32_t v = adj[ei];
						if (stamp[v] != cur_stamp)
						{
							stamp[v] = cur_stamp;
							queue.push_back(v);
							if (queue.size() >= 512) break;
						}
					}
				}
				total_deps += queue.size(); // Lakos CCD counts each component itself + transitive deps
			}

			const double avg_cd = static_cast<double>(total_deps) / static_cast<double>(roots.size());
			const double nn = static_cast<double>(active.size());
			// Balanced binary tree ACD approximation: (N + 1) * log2(N + 1) - N divided by N
			const double ccd_bt = ((nn + 1.0) * std::log2(nn + 1.0) - nn) / nn;
			return ccd_bt > 0.1 ? std::max(0.1, avg_cd / ccd_bt) : 1.0;
		}

		// Fast copy-paste / clone detector: finds repeated normalized 4-line windows (ignoring short/brace/comment
		// lines) with exact 1-based line numbers and snippets.
		std::vector<duplicate_block_location> find_duplicate_blocks_impl(const core::file_path& path,
		                                                                 const size_t max_results, uint16_t* total_out)
		{
			std::vector<duplicate_block_location> locs;
			if (total_out) *total_out = 0;
			const auto text = read_small_file(path);
			if (text.size() < 256) return locs;

			struct norm_line
			{
				uint64_t hash = 0;
				uint32_t line_no = 0;
				std::string_view snippet;
			};
			std::vector<norm_line> lines;
			lines.reserve(256);
			size_t pos = 0;
			uint32_t line_no = 1;
			while (pos < text.size())
			{
				auto end = text.find('\n', pos);
				if (end == std::string::npos) end = text.size();
				std::string_view ln(text.data() + pos, end - pos);
				pos = end + 1;
				const uint32_t cur_ln = line_no++;
				while (!ln.empty() && (ln.front() == ' ' || ln.front() == '\t' || ln.front() == '\r'))
					ln.remove_prefix(1);
				while (!ln.empty() && (ln.back() == ' ' || ln.back() == '\t' || ln.back() == '\r')) ln.remove_suffix(1);
				if (ln.size() < 18 || ln.starts_with("//") || ln.starts_with("/*") || ln.starts_with("*") ||
				    ln.starts_with("#include") || ln.starts_with("using ") || ln.starts_with("import "))
					continue;
				uint64_t h = 14695981039346656037ULL;
				for (const char c : ln)
				{
					if (c == ' ' || c == '\t') continue;
					h ^= static_cast<uint8_t>(c);
					h *= 1099511628211ULL;
				}
				lines.push_back({h, cur_ln, ln.substr(0, std::min<size_t>(ln.size(), 96))});
			}

			if (lines.size() < 8) return locs;
			std::unordered_map<uint64_t, uint32_t> first_line;
			first_line.reserve(lines.size());
			uint32_t dups = 0;
			for (size_t i = 0; i + 4 <= lines.size(); ++i)
			{
				uint64_t wh = 14695981039346656037ULL;
				for (size_t k = 0; k < 4; ++k)
				{
					wh ^= lines[i + k].hash;
					wh *= 1099511628211ULL;
				}
				const auto [it, inserted] = first_line.emplace(wh, lines[i].line_no);
				if (!inserted)
				{
					++dups;
					if (locs.size() < max_results)
						locs.push_back({it->second, lines[i].line_no, std::string(lines[i].snippet)});
					i += 3; // advance past overlapping window so one 8-line clone counts cleanly once
				}
			}
			if (total_out) *total_out = static_cast<uint16_t>(std::min<uint32_t>(dups, 65535u));
			return locs;
		}

		uint16_t count_duplicate_blocks_impl(const core::file_path& path)
		{
			uint16_t total = 0;
			(void)find_duplicate_blocks_impl(path, 0, &total);
			return total;
		}

		health_breakdown compute_health_breakdown_impl(const file_record& f) noexcept
		{
			health_breakdown b;
			if (!code::is_code_category(f.cat)) return b;
			if (f.max_complexity > 10)
			{
				if (f.max_complexity <= 45) b.complexity = static_cast<float>(f.max_complexity - 10) * 0.06f;
				else
					b.complexity =
						2.1f + std::min(2.1f, static_cast<float>(std::log2(static_cast<double>(f.max_complexity) / 45.0)) *
						                          0.65f);
			}
			if (f.max_nesting > 3) b.nesting = std::min(1.8f, static_cast<float>(f.max_nesting - 3) * 0.45f);
			if (f.bytes > 30000)
				b.size = std::min(1.5f, static_cast<float>(std::log2(static_cast<double>(f.bytes) / 30000.0)) * 0.50f);
			if (f.out_degree > 12) b.coupling = std::min(1.2f, static_cast<float>(f.out_degree - 12) * 0.08f);
			if (f.in_cycle) b.cycle = 1.2f;
			if (f.duplicate_blocks > 0) b.duplication = std::min(1.2f, static_cast<float>(f.duplicate_blocks) * 0.30f);
			b.score = std::clamp(
				10.0f - (b.complexity + b.nesting + b.size + b.coupling + b.cycle + b.duplication), 1.0f, 10.0f);
			return b;
		}

		float compute_file_health(const file_record& f) noexcept
		{
			return compute_health_breakdown_impl(f).score;
		}

		bool is_test_filename(const std::string_view name, const std::string_view rel_path) noexcept
		{
			return core::ifind(name, "test") != std::string_view::npos ||
			       core::ifind(rel_path, "/tests/") != std::string_view::npos ||
			       core::ifind(rel_path, "/test/") != std::string_view::npos ||
			       core::ifind(name, "_spec.") != std::string_view::npos ||
			       core::ifind(name, ".spec.") != std::string_view::npos;
		}

		// Builds a compact Dependency Structure Matrix (DSM) over the top 24 most-connected files, sorted so
		// foundational high-fan-in files come first (lower triangle = clean layered deps, upper = cycles/violations).
		void build_dsm(model& m, const std::span<const std::pair<uint32_t, uint32_t>> raw_edges)
		{
			m.dsm = {};
			if (raw_edges.empty()) return;

			std::vector<uint32_t> pool;
			pool.reserve(m.files.size());
			for (uint32_t fid = 0; fid < static_cast<uint32_t>(m.files.size()); ++fid)
				if (m.files[fid].in_degree + m.files[fid].out_degree > 0) pool.push_back(fid);
			if (pool.empty()) return;

			constexpr size_t max_dsm = 24;
			if (pool.size() > max_dsm)
			{
				std::ranges::partial_sort(pool, pool.begin() + max_dsm, [&](const uint32_t a, const uint32_t b)
				{
					const auto sa = m.files[a].in_degree * 3 + m.files[a].out_degree * 2 +
					                (m.files[a].in_cycle ? 8u : 0u);
					const auto sb = m.files[b].in_degree * 3 + m.files[b].out_degree * 2 +
					                (m.files[b].in_cycle ? 8u : 0u);
					return sa > sb;
				});
				pool.resize(max_dsm);
			}

			// Order DSM rows by Kahn's topological sort (breaking ties by Instability ascending) so any acyclic
			// subgraph produces a strictly lower-triangular matrix with ZERO false upward violation cells!
			const size_t n = pool.size();
			std::unordered_map<uint32_t, size_t> raw_slot;
			for (size_t i = 0; i < n; ++i) raw_slot.emplace(pool[i], i);

			std::vector<std::vector<size_t>> sub_dependents(n); // col -> rows that depend on col
			std::vector<uint32_t> sub_out(n, 0);                // how many deps inside DSM each node still waits on
			for (const auto& [u, v] : raw_edges)
			{
				const auto iu = raw_slot.find(u);
				const auto iv = raw_slot.find(v);
				if (iu == raw_slot.end() || iv == raw_slot.end() || iu->second == iv->second) continue;
				sub_dependents[iv->second].push_back(iu->second);
				++sub_out[iu->second];
			}

			std::vector<uint8_t> placed(n, 0);
			std::vector<uint32_t> ordered;
			ordered.reserve(n);
			for (size_t step = 0; step < n; ++step)
			{
				size_t pick = n;
				uint32_t best_wait = std::numeric_limits<uint32_t>::max();
				for (size_t i = 0; i < n; ++i)
				{
					if (placed[i]) continue;
					const bool better =
						sub_out[i] < best_wait ||
						(sub_out[i] == best_wait &&
					     (m.files[pool[i]].instability < m.files[pool[pick]].instability ||
					      (std::abs(m.files[pool[i]].instability - m.files[pool[pick]].instability) <= 0.001f &&
					       m.files[pool[i]].in_degree > m.files[pool[pick]].in_degree)));
					if (better)
					{
						best_wait = sub_out[i];
						pick = i;
					}
				}
				if (pick == n) break;
				placed[pick] = 1;
				ordered.push_back(pool[pick]);
				for (const size_t dep_row : sub_dependents[pick])
					if (sub_out[dep_row] > 0) --sub_out[dep_row];
			}
			pool = std::move(ordered);

			std::unordered_map<uint32_t, size_t> fid_to_slot;
			m.dsm.nodes.reserve(n);
			for (size_t i = 0; i < n; ++i)
			{
				const uint32_t fid = pool[i];
				const auto& f = m.files[fid];
				dep_node dn;
				dn.label = graph_file_label(f);
				dn.subtitle = f.rel_path;
				dn.file_id = static_cast<int32_t>(fid);
				dn.repo_index = f.repo_index;
				dn.cat = f.cat;
				dn.in_degree = f.in_degree;
				dn.out_degree = f.out_degree;
				dn.instability = f.instability;
				dn.health_score = f.health_score;
				dn.in_cycle = f.in_cycle;
				dn.dirty = f.git_code != 0 || f.in_review;
				fid_to_slot.emplace(fid, i);
				m.dsm.nodes.push_back(std::move(dn));
			}

			m.dsm.cells.assign(n * n, 0u);
			for (const auto& [u, v] : raw_edges)
			{
				const auto iu = fid_to_slot.find(u);
				const auto iv = fid_to_slot.find(v);
				if (iu == fid_to_slot.end() || iv == fid_to_slot.end() || iu->second == iv->second) continue;
				const size_t row = iu->second; // dependent
				const size_t col = iv->second; // dependency
				const bool upward = row < col; // dependency sits at a higher/more volatile layer than dependent!
				const uint8_t val = upward || (m.files[u].in_cycle && m.files[v].in_cycle) ? 2u : 1u;
				if (m.dsm.cells[row * n + col] < val)
				{
					if (val == 2u && m.dsm.cells[row * n + col] != 2u) ++m.dsm.cycle_cells;
					m.dsm.cells[row * n + col] = val;
				}
			}
		}

		change_briefing build_change_briefing(
			model& m, const build_request& req, const std::span<const std::pair<uint32_t, uint32_t>> raw_edges,
			const std::vector<std::pair<uint32_t, std::pair<uint32_t, float>>>& global_temporal)
		{
			change_briefing cb;
			std::unordered_set<uint32_t> changed_set;
			std::vector<uint32_t> changed_fids;

			for (uint32_t fid = 0; fid < static_cast<uint32_t>(m.files.size()); ++fid)
			{
				const auto& f = m.files[fid];
				const bool is_changed = req.review_known ? f.in_review : f.git_code != 0;
				if (!is_changed) continue;
				changed_set.insert(fid);
				changed_fids.push_back(fid);
			}
			if (changed_fids.empty()) return cb;

			// Build quick test-file path lookup across workspace
			std::vector<core::file_path> all_paths;
			all_paths.reserve(m.files.size());
			for (const auto& f : m.files) all_paths.push_back(f.path);

			// Build incoming-dependent adjacency for changed files to compute exact 1-hop blast radius
			std::unordered_map<uint32_t, std::vector<uint32_t>> incoming_for_changed;
			std::unordered_set<uint32_t> blast_set;
			for (const auto& [u, v] : raw_edges)
			{
				if (changed_set.contains(v))
				{
					incoming_for_changed[v].push_back(u);
					if (!changed_set.contains(u)) blast_set.insert(u);
				}
			}

			// Map strong temporal couples (strength >= 0.50) touching changed files
			std::unordered_set<uint32_t> missing_twin_set;
			std::unordered_map<uint32_t, std::pair<uint32_t, float>> best_missing_temporal;
			for (const auto& [a, bf] : global_temporal)
			{
				const uint32_t b = bf.first;
				const float strength = bf.second;
				if (strength < 0.50f) continue;
				const bool ac = changed_set.contains(a);
				const bool bc = changed_set.contains(b);
				if (ac && !bc)
				{
					missing_twin_set.insert(b);
					if (!best_missing_temporal.contains(a) || strength > best_missing_temporal[a].second)
						best_missing_temporal[a] = {b, strength};
				}
				else if (bc && !ac)
				{
					missing_twin_set.insert(a);
					if (!best_missing_temporal.contains(b) || strength > best_missing_temporal[b].second)
						best_missing_temporal[b] = {a, strength};
				}
			}

			// Track which repos already have at least one updated test file so shared-suite repos (tests.cpp)
			// don't emit false-positive missing-test warnings on every unrelated source file!
			std::unordered_set<int16_t> repos_with_updated_tests;
			for (const uint32_t fid : changed_fids)
				if (is_test_filename(m.files[fid].name, m.files[fid].rel_path))
					repos_with_updated_tests.insert(m.files[fid].repo_index);

			// Duplicate block check on changed code files (bounded to first 40 files so always < 2 ms)
			size_t dup_checked = 0;
			cb.items.reserve(changed_fids.size());
			for (const uint32_t fid : changed_fids)
			{
				auto& f = m.files[fid];
				if (code::is_code_category(f.cat) && dup_checked < 40)
				{
					f.duplicate_blocks = count_duplicate_blocks_impl(f.path);
					++dup_checked;
				}

				change_review_item item;
				item.file_id = fid;
				item.added = req.review_known ? f.review_added : f.git_added;
				item.removed = req.review_known ? f.review_removed : f.git_removed;
				item.complexity_delta = f.complexity_delta;
				item.findings = f.findings;
				item.worst_finding = f.worst_finding;
				item.max_complexity = f.max_complexity;
				item.max_nesting = f.max_nesting;
				item.health_score = f.health_score;
				item.blast_radius_count = f.in_degree;
				item.duplicate_blocks = f.duplicate_blocks;
				item.in_cycle = f.in_cycle;
				item.reviewed = f.is_reviewed;

				const bool is_test = is_test_filename(f.name, f.rel_path);
				const bool is_code = code::is_code_category(f.cat);
				const bool is_core = is_code && !is_test && (f.cat == code::category::cpp_header || f.in_degree >= 3);
				item.role = !is_code ? 3u : (is_test ? 2u : (is_core ? 0u : 1u));

				if (const auto cs_it = req.changed_symbols_by_path.find(norm_path(f.path.str()));
				    cs_it != req.changed_symbols_by_path.end())
				{
					item.changed_symbols = cs_it->second;
					cb.total_changed_functions += static_cast<uint32_t>(item.changed_symbols.size());
				}

				// Check test pairing & temporal twin for non-test source files
				if (is_code && !is_test)
				{
					if (const auto test_path = cpp::find_test_counterpart(f.path, all_paths))
					{
						if (const auto tid_it = m.path_to_file.find(norm_path(test_path->str()));
						    tid_it != m.path_to_file.end())
						{
							const auto& tf = m.files[tid_it->second];
							const auto tdot = tf.name.rfind('.');
							const auto tstem = tdot == std::string::npos ? std::string_view(tf.name)
							                                             : std::string_view(tf.name).substr(0, tdot);
							const bool is_generic_suite =
								core::icmp(tstem, "tests") == 0 || core::icmp(tstem, "test") == 0;
							if (changed_set.contains(tid_it->second)) item.has_updated_test = true;
							else if (!is_generic_suite || !repos_with_updated_tests.contains(f.repo_index))
							{
								item.missing_test = true;
								item.missing_test_name = tf.name;
								missing_twin_set.insert(tid_it->second);
							}
						}
					}
					if (!item.missing_test)
					{
						if (const auto mt = best_missing_temporal.find(fid); mt != best_missing_temporal.end())
						{
							const auto& twin = m.files[mt->second.first];
							if (cb.temporal_warnings.size() < 8)
							{
								cb.temporal_warnings.push_back(std::format(
									"{} changed without {} ({:.0f}% co-change)", f.name, twin.name,
									mt->second.second * 100.0f));
							}
						}
					}
				}

				// Priority score drives causal + risk review order:
				// Core/High-Fan-In -> Complexity/Nesting/Cycles/Duplicates -> Implementation -> Tests -> Config/Docs.
				const double role_base = item.role == 0 ? 1000.0
				                                        : (item.role == 1 ? 500.0 : (item.role == 2 ? 150.0 : 40.0));
				const double risk = static_cast<double>(item.blast_radius_count) * 18.0 +
				                    static_cast<double>(item.max_complexity) * 6.0 + (item.in_cycle ? 120.0 : 0.0) +
				                    (item.missing_test ? 55.0 : 0.0) +
				                    static_cast<double>(item.duplicate_blocks) * 25.0 +
				                    std::log1p(static_cast<double>(std::max(0, item.added + item.removed))) * 8.0 +
				                    static_cast<double>(std::max<int>(0, item.complexity_delta)) * 10.0 +
				                    static_cast<double>(item.findings) * (item.worst_finding >= 2 ? 90.0 : 30.0);
				item.priority_score = role_base + risk;

				cb.total_changed_files++;
				cb.net_complexity_delta += item.complexity_delta;
				if (item.reviewed) ++cb.reviewed_files;
				cb.total_added += item.added;
				cb.total_removed += item.removed;
				if (item.in_cycle) ++cb.changed_in_cycles;
				cb.total_duplicate_blocks += item.duplicate_blocks;
				if (item.missing_test) ++cb.missing_test_count;

				cb.items.push_back(std::move(item));
			}

			std::ranges::sort(cb.items, [](const change_review_item& a, const change_review_item& b)
			{ return a.priority_score > b.priority_score; });

			cb.blast_radius_files.assign(blast_set.begin(), blast_set.end());
			cb.missing_twin_files.assign(missing_twin_set.begin(), missing_twin_set.end());

			for (const uint32_t fid : blast_set) m.files[fid].is_blast_radius = true;
			for (const uint32_t fid : missing_twin_set) m.files[fid].is_missing_twin = true;

			// Build 3-column Causal Change Impact Graph:
			// Layer 0 (left): Changed Core/Interfaces (up to 12)
			// Layer 1 (mid):  Changed Implementations/Logic (up to 14)
			// Layer 2 (right): Untouched Blast-Radius Callers + Updated/Missing Tests (up to 14)
			std::unordered_map<uint32_t, uint32_t> fid_to_node;
			auto add_impact_node = [&](const uint32_t fid, const uint8_t layer, const uint8_t role_tag)
			{
				if (fid_to_node.contains(fid)) return;
				const auto& f = m.files[fid];
				dep_node n;
				n.label = graph_file_label(f);
				n.subtitle = f.rel_path;
				n.file_id = static_cast<int32_t>(fid);
				n.repo_index = f.repo_index;
				n.cat = f.cat;
				n.in_degree = f.in_degree;
				n.out_degree = f.out_degree;
				n.commits = f.commits;
				n.instability = f.instability;
				n.health_score = f.health_score;
				n.dirty = changed_set.contains(fid);
				n.in_cycle = f.in_cycle;
				n.change_role = role_tag;
				n.layer = layer;
				fid_to_node.emplace(fid, static_cast<uint32_t>(cb.impact_graph.nodes.size()));
				cb.impact_graph.nodes.push_back(std::move(n));
			};

			size_t c0 = 0, c1 = 0, c2 = 0;
			for (const auto& it : cb.items)
			{
				if (it.role == 0 && c0 < 12)
				{
					add_impact_node(it.file_id, 0, 1);
					++c0;
				}
				else if (it.role == 1 && c1 < 14)
				{
					add_impact_node(it.file_id, 1, 2);
					++c1;
				}
				else if (it.role == 2 && c2 < 6)
				{
					add_impact_node(it.file_id, 2, 5);
					++c2;
				}
			}
			// If no files classified as core (e.g., all .cpp/.rs edits), promote top-connected impls to col 0
			if (c0 == 0 && c1 > 1)
			{
				for (auto& n : cb.impact_graph.nodes)
				{
					if (n.layer == 1 && n.in_degree > 0 && c0 < 6)
					{
						n.layer = 0;
						n.change_role = 1;
						++c0;
					}
				}
			}
			// Fill right column with highest-fan-in untouched blast-radius callers & missing twins
			for (const uint32_t fid : cb.missing_twin_files)
			{
				if (c2 >= 14) break;
				add_impact_node(fid, 2, 4);
				++c2;
			}
			std::vector<uint32_t> sorted_blast(cb.blast_radius_files.begin(), cb.blast_radius_files.end());
			std::ranges::sort(sorted_blast, [&](const uint32_t a, const uint32_t b)
			{ return m.files[a].in_degree + m.files[a].commits > m.files[b].in_degree + m.files[b].commits; });
			for (const uint32_t fid : sorted_blast)
			{
				if (c2 >= 14) break;
				add_impact_node(fid, 2, 3);
				++c2;
			}

			for (const auto& [u, v] : raw_edges)
			{
				const auto iu = fid_to_node.find(u);
				const auto iv = fid_to_node.find(v);
				if (iu != fid_to_node.end() && iv != fid_to_node.end())
				{
					const bool cyc = m.files[u].in_cycle && m.files[v].in_cycle;
					cb.impact_graph.edges.push_back({iu->second, iv->second, cyc});
				}
			}

			return cb;
		}

		struct import_lookup
		{
			std::unordered_map<std::string, std::vector<uint32_t>, core::ihash, core::ieq> by_basename;
			std::unordered_map<std::string, std::vector<uint32_t>, core::ihash, core::ieq> by_stem;
			std::unordered_map<std::string, std::vector<uint32_t>, core::ihash, core::ieq> by_mod_dir;
			std::unordered_map<std::string, std::vector<uint32_t>, core::ihash, core::ieq> by_namespace;
			std::unordered_map<uint32_t, std::unordered_set<std::string, core::ihash, core::ieq>> file_namespaces;
			// Each file's Rust crate - the nearest folder above it with a Cargo.toml - or -1: a module is its own
			// crate's, and crates cannot depend on each other in a cycle
			std::vector<int32_t> rust_crate;
		};

		std::vector<int32_t> rust_crates(const model& m)
		{
			std::unordered_map<std::string_view, int32_t, core::ihash, core::ieq> roots;
			for (const auto& f : m.files)
				if (core::icmp(f.name, "Cargo.toml") == 0)
				{
					const auto slash = f.rel_path.rfind('/');
					roots.emplace(slash == std::string::npos ? std::string_view{}
					                                         : std::string_view(f.rel_path).substr(0, slash),
					              static_cast<int32_t>(roots.size()));
				}
			std::vector<int32_t> out(m.files.size(), -1);
			if (roots.empty()) return out;
			for (size_t fid = 0; fid < m.files.size(); ++fid)
			{
				if (m.files[fid].cat != code::category::rust) continue;
				std::string_view dir = m.files[fid].rel_path;
				while (true)
				{
					const auto slash = dir.rfind('/');
					dir = slash == std::string_view::npos ? std::string_view{} : dir.substr(0, slash);
					if (const auto it = roots.find(dir); it != roots.end())
					{
						out[fid] = it->second;
						break;
					}
					if (dir.empty()) break;
				}
			}
			return out;
		}

		import_lookup build_import_lookup(const model& m, const cpp::index& idx)
		{
			import_lookup lk;
			lk.rust_crate = rust_crates(m);
			lk.by_basename.reserve(m.files.size() / 2 + 16);
			lk.by_stem.reserve(m.files.size() / 2 + 16);

			for (uint32_t fid = 0; fid < static_cast<uint32_t>(m.files.size()); ++fid)
			{
				const auto cat = m.files[fid].cat;
				if (!code::is_code_category(cat)) continue;
				const auto& name = m.files[fid].name;
				lk.by_basename[name].push_back(fid);
				if (const auto dot = name.rfind('.'); dot != std::string::npos && dot > 0)
					lk.by_stem[name.substr(0, dot)].push_back(fid);

				if (core::icmp(name, "mod.rs") == 0 || core::icmp(name, "lib.rs") == 0 ||
				    core::icmp(name, "__init__.py") == 0 || core::icmp(name, "index.ts") == 0 ||
				    core::icmp(name, "index.js") == 0)
				{
					const auto& rel = m.files[fid].rel_path;
					if (const auto s1 = rel.rfind('/'); s1 != std::string::npos && s1 > 0)
					{
						const auto s0 = rel.rfind('/', s1 - 1);
						const auto dir = s0 == std::string::npos ? rel.substr(0, s1) : rel.substr(s0 + 1, s1 - s0 - 1);
						if (!dir.empty() && core::icmp(dir, "src") != 0) lk.by_mod_dir[dir].push_back(fid);
					}
				}

				if (cat != code::category::csharp) continue;
				const auto idx_fid = idx.find_file(m.files[fid].path.str());
				if (idx_fid == 0) continue;
				for (const auto& sym : idx.in_file(idx_fid))
				{
					if (sym.kind != cpp::symbol_kind::name_space) continue;
					const auto ns_name = idx.name_of(sym);
					if (ns_name.empty()) continue;
					const auto ns_scope = idx.scope_of(sym);
					const std::string full_ns =
						ns_scope.empty() ? std::string(ns_name) : std::format("{}.{}", ns_scope, ns_name);
					lk.file_namespaces[fid].insert(full_ns);
					auto& vec = lk.by_namespace[full_ns];
					if (vec.size() < 8) vec.push_back(fid);
				}
			}
			return lk;
		}

		std::string resolve_relative_import(const std::string_view src_rel, const std::string_view rel_imp)
		{
			std::vector<std::string_view> parts;
			if (const auto last_sl = src_rel.rfind('/'); last_sl != std::string_view::npos)
			{
				for (size_t p = 0; p < last_sl;)
				{
					const auto sl = src_rel.find('/', p);
					const auto end = (sl == std::string_view::npos || sl > last_sl) ? last_sl : sl;
					if (end > p) parts.push_back(src_rel.substr(p, end - p));
					p = end + 1;
				}
			}
			for (size_t p = 0; p < rel_imp.size();)
			{
				const auto sl = rel_imp.find('/', p);
				const auto end = sl == std::string_view::npos ? rel_imp.size() : sl;
				const auto seg = rel_imp.substr(p, end - p);
				if (seg == "..")
				{
					if (!parts.empty()) parts.pop_back();
				}
				else if (!seg.empty() && seg != ".") parts.push_back(seg);
				p = end + 1;
			}
			std::string out;
			for (const auto& s : parts)
			{
				if (!out.empty()) out.push_back('/');
				out.append(s);
			}
			return out;
		}

		std::string normalize_import_hint(const code::category src_cat, const std::string_view src_rel,
		                                  const std::string_view raw_inc)
		{
			auto inc_str = norm_path(raw_inc);
			if (src_cat == code::category::rust)
			{
				if (inc_str.starts_with("crate::") || inc_str.starts_with("super::")) inc_str.erase(0, 7);
				else if (inc_str.starts_with("self::")) inc_str.erase(0, 6);
				std::string slashed;
				for (size_t k = 0; k < inc_str.size(); ++k)
				{
					if (inc_str[k] == ':' && k + 1 < inc_str.size() && inc_str[k + 1] == ':')
					{
						slashed.push_back('/');
						++k;
					}
					else slashed.push_back(inc_str[k]);
				}
				return slashed;
			}
			if (src_cat == code::category::typescript)
			{
				if (inc_str.starts_with("node:")) return {};
				if (inc_str.starts_with("./") || inc_str.starts_with("../"))
					return resolve_relative_import(src_rel, inc_str);
				return inc_str;
			}
			if (src_cat == code::category::csharp || src_cat == code::category::scripts)
				std::ranges::replace(inc_str, '.', '/');
			return inc_str;
		}

		bool resolve_csharp_using(const model& m, const import_lookup& lk, const uint32_t src_fid,
		                          const std::string_view raw_inc, std::vector<std::pair<uint32_t, uint32_t>>& raw_edges)
		{
			const auto own_it = lk.file_namespaces.find(src_fid);
			if (own_it != lk.file_namespaces.end() && own_it->second.contains(raw_inc)) return true;
			const auto ns_it = lk.by_namespace.find(raw_inc);
			if (ns_it == lk.by_namespace.end()) return false;

			const auto src_repo = m.files[src_fid].repo_index;
			uint32_t added = 0;
			for (const bool same_repo_only : {true, false})
			{
				for (const uint32_t cand_fid : ns_it->second)
				{
					if (cand_fid == src_fid) continue;
					if (same_repo_only != (m.files[cand_fid].repo_index == src_repo)) continue;
					if (own_it != lk.file_namespaces.end())
					{
						if (const auto cit = lk.file_namespaces.find(cand_fid); cit != lk.file_namespaces.end())
						{
							bool shared = false;
							for (const auto& ns : own_it->second)
								if (cit->second.contains(ns))
								{
									shared = true;
									break;
								}
							if (shared) continue;
						}
					}
					raw_edges.emplace_back(src_fid, cand_fid);
					if (++added >= 2) return true;
				}
				if (added > 0) return true;
			}
			return false;
		}

		uint32_t match_import_segment(const model& m, const import_lookup& lk, const uint32_t src_fid,
		                              const bool bare_angled_cpp, const std::string_view full_hint,
		                              const std::string_view seg)
		{
			if (seg.empty()) return std::numeric_limits<uint32_t>::max();
			const auto src_repo = m.files[src_fid].repo_index;
			const auto src_cat = m.files[src_fid].cat;
			uint32_t best = std::numeric_limits<uint32_t>::max();
			int best_score = -1;

			auto ends_at_boundary = [](const std::string_view hay, const std::string_view needle)
			{
				return hay.size() >= needle.size() && core::icmp(hay.substr(hay.size() - needle.size()), needle) == 0 &&
				       (hay.size() == needle.size() || hay[hay.size() - needle.size() - 1] == '/');
			};
			auto score_list = [&](const std::vector<uint32_t>& cands, const int base_bonus)
			{
				// A Rust module names code of its own crate; a Python import or a TypeScript package, code of its own
				// repository: a file of that name elsewhere is a namesake, as each repository's logging.rs is
				const auto own_repo_only = src_cat == code::category::scripts || src_cat == code::category::typescript;
				const auto own_crate_only = src_cat == code::category::rust;
				for (const uint32_t cand_fid : cands)
				{
					if (cand_fid == src_fid) continue;
					if (own_repo_only && m.files[cand_fid].repo_index != src_repo) continue;
					if (own_crate_only &&
					    (m.files[cand_fid].repo_index != src_repo || lk.rust_crate[cand_fid] != lk.rust_crate[src_fid]))
						continue;
					const auto& rel = m.files[cand_fid].rel_path;
					if (bare_angled_cpp && rel.find('/') != std::string::npos) continue;
					const auto dot = rel.rfind('.');
					const auto last_sl = rel.rfind('/');
					const std::string_view rel_no_ext =
						(dot != std::string::npos && (last_sl == std::string::npos || dot > last_sl))
						    ? std::string_view(rel).substr(0, dot)
						    : std::string_view(rel);
					int score = base_bonus;
					if (ends_at_boundary(rel, full_hint) || ends_at_boundary(rel_no_ext, full_hint)) score += 100;
					else if (core::ifind(rel, full_hint) != std::string_view::npos) score += 60;
					if (m.files[cand_fid].repo_index == src_repo) score += 25;
					if (m.files[cand_fid].cat == src_cat ||
					    (src_cat == code::category::cpp_source && m.files[cand_fid].cat == code::category::cpp_header))
						score += 10;
					if (score > best_score)
					{
						best_score = score;
						best = cand_fid;
					}
				}
			};
			if (const auto it = lk.by_basename.find(seg); it != lk.by_basename.end()) score_list(it->second, 0);
			if (const auto it = lk.by_stem.find(seg); it != lk.by_stem.end()) score_list(it->second, 0);
			if (const auto it = lk.by_mod_dir.find(seg); it != lk.by_mod_dir.end()) score_list(it->second, 5);
			return best_score >= 35 ? best : std::numeric_limits<uint32_t>::max();
		}

		dep_node make_file_dep_node(const file_record& f, const uint32_t fid, const uint8_t layer)
		{
			dep_node n;
			n.label = graph_file_label(f);
			n.subtitle = f.rel_path;
			n.file_id = static_cast<int32_t>(fid);
			n.repo_index = f.repo_index;
			n.cat = f.cat;
			n.in_degree = f.in_degree;
			n.out_degree = f.out_degree;
			n.commits = f.commits;
			n.instability = f.instability;
			n.in_cycle = f.in_cycle;
			n.dirty = f.git_code != 0 || f.in_review;
			n.layer = layer;
			return n;
		}

		void build_stratified_includes(model& m, const std::span<const std::pair<uint32_t, uint32_t>> raw_edges)
		{
			std::vector<std::pair<uint32_t, uint8_t>> selected;
			std::unordered_set<uint32_t> picked;
			constexpr size_t per_layer = 12;

			auto add_top = [&](std::vector<uint32_t>& pool, const uint8_t layer, auto score_fn)
			{
				const auto take = std::min(per_layer, pool.size());
				std::ranges::partial_sort(pool, pool.begin() + static_cast<ptrdiff_t>(take),
				                          [&](const uint32_t a, const uint32_t b)
				{ return score_fn(a) > score_fn(b); });
				for (size_t i = 0; i < take; ++i)
					if (picked.insert(pool[i]).second) selected.emplace_back(pool[i], layer);
			};

			std::vector<uint32_t> core_files, mid_files, consumers;
			for (uint32_t fid = 0; fid < static_cast<uint32_t>(m.files.size()); ++fid)
			{
				const auto& f = m.files[fid];
				if (f.in_degree + f.out_degree == 0) continue;
				if (f.in_degree >= 3 && f.out_degree <= f.in_degree) core_files.push_back(fid);
				else if (f.out_degree > f.in_degree) consumers.push_back(fid);
				else mid_files.push_back(fid);
			}
			add_top(core_files, 0, [&](const uint32_t f) { return m.files[f].in_degree * 4 + m.files[f].out_degree; });
			add_top(mid_files, 1,
			        [&](const uint32_t f) { return m.files[f].in_degree * 2 + m.files[f].out_degree * 2; });
			add_top(consumers, 2, [&](const uint32_t f) { return m.files[f].out_degree * 3 + m.files[f].commits * 2; });

			std::unordered_map<uint32_t, uint32_t> fid_to_node;
			m.includes_graph.nodes.reserve(selected.size());
			for (const auto& [fid, layer] : selected)
			{
				fid_to_node.emplace(fid, static_cast<uint32_t>(m.includes_graph.nodes.size()));
				m.includes_graph.nodes.push_back(make_file_dep_node(m.files[fid], fid, layer));
			}
			for (const auto& [u, v] : raw_edges)
			{
				const auto iu = fid_to_node.find(u);
				const auto iv = fid_to_node.find(v);
				if (iu != fid_to_node.end() && iv != fid_to_node.end())
					m.includes_graph.edges.push_back(
						{iu->second, iv->second, m.files[u].in_cycle && m.files[v].in_cycle});
			}
		}

		void build_active_file_neighborhood(model& m, const core::file_path& active_file,
		                                    const std::span<const std::pair<uint32_t, uint32_t>> raw_edges)
		{
			if (active_file.is_empty()) return;
			const auto it = m.path_to_file.find(norm_path(active_file.str()));
			if (it == m.path_to_file.end()) return;

			const uint32_t afid = it->second;
			std::vector<uint32_t> outgoing, incoming;
			for (const auto& [u, v] : raw_edges)
			{
				if (u == afid) outgoing.push_back(v);
				else if (v == afid) incoming.push_back(u);
			}
			constexpr size_t max_side = 16;
			if (outgoing.size() > max_side) outgoing.resize(max_side);
			if (incoming.size() > max_side) incoming.resize(max_side);

			auto push_node = [&](const uint32_t fid, const uint8_t layer) -> uint32_t
			{
				const auto ni = static_cast<uint32_t>(m.active_file_graph.nodes.size());
				m.active_file_graph.nodes.push_back(make_file_dep_node(m.files[fid], fid, layer));
				return ni;
			};
			const uint32_t center_ni = push_node(afid, 1);
			for (const uint32_t dep_fid : outgoing)
				m.active_file_graph.edges.push_back({center_ni, push_node(dep_fid, 0),
				                                     m.files[afid].in_cycle && m.files[dep_fid].in_cycle});
			for (const uint32_t user_fid : incoming)
				m.active_file_graph.edges.push_back({push_node(user_fid, 2), center_ni,
				                                     m.files[user_fid].in_cycle && m.files[afid].in_cycle});
		}

		std::vector<std::pair<uint32_t, uint32_t>> build_includes_graph(model& m, const build_request& req)
		{
			std::vector<std::pair<uint32_t, uint32_t>> raw_edges;
			if (!req.cpp_index) return raw_edges;

			const auto lk = build_import_lookup(m, *req.cpp_index);

			req.cpp_index->for_each_includes(
				[&](const uint32_t idx_file, const std::span<const cpp::include_entry> incs)
			{
				const auto src_it = m.path_to_file.find(norm_path(req.cpp_index->file_path(idx_file)));
				if (src_it == m.path_to_file.end()) return;
				const uint32_t src_fid = src_it->second;
				const auto src_cat = m.files[src_fid].cat;
				const auto& src_rel = m.files[src_fid].rel_path;
				const bool is_cpp = src_cat == code::category::cpp_source || src_cat == code::category::cpp_header;

				for (const auto& inc : incs)
				{
					// Rust `mod child;` declarations establish the module tree rather than usage dependencies;
					// excluding them prevents false parent<->child cycles when a submodule uses `crate::...`.
					if (src_cat == code::category::rust && inc.angled) continue;

					const auto raw_inc = req.cpp_index->include_name(inc);
					if (src_cat == code::category::csharp && resolve_csharp_using(m, lk, src_fid, raw_inc, raw_edges))
						continue;

					const auto inc_str = normalize_import_hint(src_cat, src_rel, raw_inc);
					if (inc_str.empty()) continue;
					const bool bare_angled_cpp = is_cpp && inc.angled && inc_str.find('/') == std::string::npos;

					const auto slash = inc_str.rfind('/');
					const std::string_view base = slash == std::string::npos
					                                  ? std::string_view(inc_str)
					                                  : std::string_view(inc_str).substr(slash + 1);
					uint32_t best = match_import_segment(m, lk, src_fid, bare_angled_cpp, inc_str, base);
					if (best == std::numeric_limits<uint32_t>::max() && src_cat == code::category::rust &&
					    slash != std::string::npos && slash > 0)
					{
						const auto parent_hint = std::string_view(inc_str).substr(0, slash);
						const auto pslash = parent_hint.rfind('/');
						const auto parent_seg =
							pslash == std::string_view::npos ? parent_hint : parent_hint.substr(pslash + 1);
						best = match_import_segment(m, lk, src_fid, false, parent_hint, parent_seg);
					}
					if (best != std::numeric_limits<uint32_t>::max()) raw_edges.emplace_back(src_fid, best);
				}
			});

			std::ranges::sort(raw_edges);
			raw_edges.erase(std::unique(raw_edges.begin(), raw_edges.end()), raw_edges.end());
			// A header that includes its implementation part, which includes it back, is one unit and no cycle: the
			// part depends on the header, and the header's include of it only places the definitions
			const auto all_edges = raw_edges;
			std::erase_if(raw_edges, [&](const std::pair<uint32_t, uint32_t>& e)
			{
				return code::is_implementation_part(m.files[e.second].rel_path) &&
				       !code::is_implementation_part(m.files[e.first].rel_path) &&
				       std::ranges::binary_search(all_edges, std::pair{e.second, e.first});
			});
			m.total_include_edges = static_cast<uint32_t>(raw_edges.size());
			if (raw_edges.empty()) return raw_edges;

			std::vector<uint32_t> in_deg(m.files.size(), 0u);
			std::vector<uint32_t> out_deg(m.files.size(), 0u);
			for (const auto& [u, v] : raw_edges)
			{
				++out_deg[u];
				++in_deg[v];
			}
			for (size_t fid = 0; fid < m.files.size(); ++fid)
			{
				auto& f = m.files[fid];
				f.in_degree = in_deg[fid];
				f.out_degree = out_deg[fid];
				const uint32_t deg = in_deg[fid] + out_deg[fid];
				f.instability = deg > 0 ? static_cast<float>(out_deg[fid]) / static_cast<float>(deg) : 0.0f;
			}

			const auto scc = compute_tarjan_scc(m.files.size(), raw_edges);
			m.cycle_count = scc.cycle_count;
			m.cyclic_files = scc.cyclic_nodes;
			std::unordered_map<int32_t, size_t> comp_to_group;
			for (size_t fid = 0; fid < m.files.size(); ++fid)
			{
				const int32_t cid = scc.comp_id[fid];
				if (cid >= 0 && scc.comp_size[static_cast<size_t>(cid)] >= 2)
				{
					m.files[fid].in_cycle = true;
					auto [it, ins] = comp_to_group.emplace(cid, m.cycles.size());
					if (ins) m.cycles.emplace_back();
					m.cycles[it->second].file_ids.push_back(static_cast<uint32_t>(fid));
				}
			}
			std::ranges::sort(m.cycles, [](const cycle_group& a, const cycle_group& b)
			{ return a.file_ids.size() > b.file_ids.size(); });
			m.nccd = compute_lakos_nccd(m.files.size(), raw_edges, in_deg, out_deg);

			build_stratified_includes(m, raw_edges);
			build_active_file_neighborhood(m, req.active_file, raw_edges);
			return raw_edges;
		}

		// Squarified treemap helper: computes worst aspect ratio if `row` is laid across strip `side`.
		double worst_ratio(const std::span<const double> row, const double sum_row, const double side)
		{
			if (row.empty() || side <= 0.0 || sum_row <= 0.0) return 1e18;
			const double s2 = side * side;
			const double sum2 = sum_row * sum_row;
			double worst = 0.0;
			for (const double a : row)
			{
				if (a <= 0.0) continue;
				const double r = std::max((s2 * a) / sum2, sum2 / (s2 * a));
				if (r > worst) worst = r;
			}
			return worst;
		}

		void squarify_children(const model& m, std::vector<uint32_t>& child_indices, const core::recti rect,
		                       const int header_h, const int min_tile_px, std::vector<treemap_tile>& out)
		{
			if (child_indices.empty() || rect.width() < min_tile_px || rect.height() < min_tile_px) return;

			std::ranges::sort(child_indices, [&](const uint32_t a, const uint32_t b)
			{ return m.tree[a].weight > m.tree[b].weight; });

			uint64_t total_w = 0;
			for (const uint32_t idx : child_indices) total_w += m.tree[idx].weight;
			if (total_w == 0) return;

			core::recti rem = rect;
			size_t pos = 0;
			std::vector<double> areas;
			areas.reserve(child_indices.size());

			while (pos < child_indices.size() && rem.width() >= min_tile_px && rem.height() >= min_tile_px)
			{
				const double rem_area = static_cast<double>(rem.width()) * static_cast<double>(rem.height());
				uint64_t rem_weight = 0;
				for (size_t i = pos; i < child_indices.size(); ++i) rem_weight += m.tree[child_indices[i]].weight;
				if (rem_weight == 0) break;

				const bool vertical_strip = rem.width() >= rem.height();
				const double side = static_cast<double>(vertical_strip ? rem.height() : rem.width());

				areas.clear();
				double row_sum = 0.0;
				size_t end = pos;
				while (end < child_indices.size())
				{
					const double a = rem_area * (static_cast<double>(m.tree[child_indices[end]].weight) / rem_weight);
					if (!areas.empty())
					{
						const double before = worst_ratio(areas, row_sum, side);
						areas.push_back(a);
						const double after = worst_ratio(areas, row_sum + a, side);
						if (after > before)
						{
							areas.pop_back();
							break;
						}
					}
					else areas.push_back(a);
					row_sum += a;
					++end;
				}
				if (end == pos)
				{
					end = pos + 1;
					row_sum = rem_area;
				}

				const int strip_thick = std::clamp(core::round(row_sum / std::max(1.0, side)), 1,
				                                   vertical_strip ? rem.width() : rem.height());
				int cursor = vertical_strip ? rem.top : rem.left;
				const int limit = vertical_strip ? rem.bottom : rem.right;

				for (size_t i = pos; i < end; ++i)
				{
					const uint32_t node_idx = child_indices[i];
					const double frac = row_sum > 0.0 ? areas[i - pos] / row_sum : 1.0 / static_cast<double>(end - pos);
					const int span = i + 1 == end ? std::max(1, limit - cursor)
					                              : std::max(1, std::min(limit - cursor, core::round(frac * side)));
					core::recti tile = vertical_strip
					                       ? core::recti{rem.left, cursor, rem.left + strip_thick, cursor + span}
					                       : core::recti{cursor, rem.top, cursor + span, rem.top + strip_thick};
					cursor += span;

					const auto& node = m.tree[node_idx];
					const int inner_w = tile.width() - 4;
					const int inner_h = tile.height() - header_h - 3;
					const int64_t inner_area = inner_w > 0 && inner_h > 0 ? static_cast<int64_t>(inner_w) * inner_h : 0;
					const int64_t min_child_area = static_cast<int64_t>(min_tile_px) * min_tile_px * 12;
					const bool can_recurse = node.file_id < 0 && node.child_count > 0 &&
					                         tile.width() >= min_tile_px * 8 &&
					                         tile.height() >= header_h + min_tile_px * 6 &&
					                         inner_area >= static_cast<int64_t>(node.child_count) * min_child_area;
					if (can_recurse)
					{
						out.push_back({node_idx, -1, {tile.left, tile.top, tile.right, tile.top + header_h}, true});
						std::vector<uint32_t> nested;
						nested.reserve(node.child_count);
						for (uint32_t c = 0; c < node.child_count; ++c) nested.push_back(node.first_child + c);
						const core::recti inner{tile.left + 2, tile.top + header_h + 1, tile.right - 2,
						                        tile.bottom - 2};
						squarify_children(m, nested, inner, std::max(12, header_h - 2), min_tile_px, out);
					}
					else if (tile.width() >= min_tile_px && tile.height() >= min_tile_px)
					{
						out.push_back({node_idx, node.file_id, tile, false});
					}
				}

				if (vertical_strip) rem.left += strip_thick;
				else rem.top += strip_thick;
				pos = end;
			}
		}
		void populate_file_table(model& m, const build_request& req, std::vector<std::string>& repo_prefixes)
		{
			m.files.reserve(req.files.size());
			m.path_to_file.reserve(req.files.size());

			std::unordered_map<std::string, const build_request::review_snap*, core::ihash, core::ieq> review_set;
			for (const auto& rc : req.review_changes) review_set.emplace(norm_path(rc.path), &rc);

			repo_prefixes.reserve(req.repos.size());
			m.repo_paths.reserve(req.repos.size());
			m.repo_names.reserve(req.repos.size());
			for (const auto& r : req.repos)
			{
				m.repo_paths.push_back(r.path);
				m.repo_names.push_back(r.name);
				if (r.git)
				{
					++m.repos_total;
					if (r.history) ++m.repos_with_history;
				}
				auto p = norm_path(r.path.str());
				if (!p.empty() && p.back() != '/') p.push_back('/');
				repo_prefixes.push_back(std::move(p));
			}

			for (const auto& sf : req.files)
			{
				const uint32_t fid = static_cast<uint32_t>(m.files.size());
				const auto full_norm = norm_path(sf.path.str());
				file_record fr;
				fr.path = sf.path;
				fr.rel_path = sf.rel_path;
				fr.name = sf.name;
				fr.cat = code::classify_file(sf.name);
				++m.category_counts[static_cast<size_t>(fr.cat)];
				fr.bytes = sf.bytes;
				fr.modified_day = code::ticks_to_day(sf.modified_time);
				if (const auto rv = review_set.find(full_norm); rv != review_set.end())
				{
					const auto& rc = *rv->second;
					fr.in_review = true;
					fr.review_added = rc.added;
					fr.review_removed = rc.removed;
					fr.complexity_delta = static_cast<int16_t>(std::clamp(rc.complexity_delta, -32000, 32000));
					fr.findings = rc.findings;
					fr.worst_finding = rc.worst;
				}
				fr.is_reviewed = req.reviewed_paths.contains(full_norm);
				fr.is_test = is_test_filename(sf.name, sf.rel_path);
				fr.is_generated = code::is_generated_or_vendored(sf.rel_path);

				size_t best_len = 0;
				for (size_t ri = 0; ri < repo_prefixes.size(); ++ri)
				{
					if (full_norm.size() > repo_prefixes[ri].size() && repo_prefixes[ri].size() > best_len &&
					    core::icmp(std::string_view(full_norm).substr(0, repo_prefixes[ri].size()), repo_prefixes[ri]) ==
					        0)
					{
						best_len = repo_prefixes[ri].size();
						fr.repo_index = static_cast<int16_t>(ri);
					}
				}

				if (req.cpp_index)
				{
					if (const auto idx_fid = req.cpp_index->find_file(sf.path.str()); idx_fid != 0)
					{
						const auto syms = req.cpp_index->in_file(idx_fid);
						fr.symbols = static_cast<uint32_t>(syms.size());
						for (const auto& s : syms)
						{
							if (s.complexity > fr.max_complexity)
							{
								fr.max_complexity = s.complexity;
								fr.worst_fn_name = std::string(req.cpp_index->name_of(s));
								fr.worst_fn_line = s.line + 1;
							}
							fr.total_complexity += s.complexity;
							if (s.max_nesting > fr.max_nesting) fr.max_nesting = s.max_nesting;
						}
						m.total_symbols += fr.symbols;
					}
				}

				m.max_file_bytes = std::max(m.max_file_bytes, fr.bytes);
				m.path_to_file.emplace(full_norm, fid);
				m.files.push_back(std::move(fr));
			}
		}

		std::vector<std::pair<uint32_t, std::pair<uint32_t, float>>> overlay_git_and_timeline(
			model& m, const build_request& req, const std::vector<std::string>& repo_prefixes)
		{
			m.file_days.resize(m.files.size());
			std::unordered_map<uint32_t, size_t> day_to_index;
			std::vector<std::unordered_set<uint32_t>> day_file_sets;
			std::vector<std::pair<uint32_t, std::pair<uint32_t, float>>> global_temporal;

			auto ensure_day = [&](const uint32_t day) -> size_t
			{
				if (const auto it = day_to_index.find(day); it != day_to_index.end()) return it->second;
				const auto idx = m.days.size();
				day_to_index.emplace(day, idx);
				m.days.push_back({.day = day});
				day_file_sets.emplace_back();
				return idx;
			};

			for (size_t ri = 0; ri < req.repos.size(); ++ri)
			{
				const auto& r = req.repos[ri];
				const auto& prefix = repo_prefixes[ri];

				if (r.status_known)
				{
					for (const auto& f : r.status.files)
					{
						++m.uncommitted_files;
						m.uncommitted_added += std::max(0, f.added);
						m.uncommitted_removed += std::max(0, f.removed);
						const auto full_norm = prefix + f.path;
						if (const auto it = m.path_to_file.find(full_norm); it != m.path_to_file.end())
						{
							auto& fr = m.files[it->second];
							fr.git_code = f.code;
							fr.git_added = std::max(0, f.added);
							fr.git_removed = std::max(0, f.removed);
							m.uncommitted_file_ids.push_back(it->second);
						}
					}
				}

				if (!r.history) continue;
				const auto& h = *r.history;
				m.total_commits += static_cast<uint32_t>(h.commits.size());

				std::vector<int32_t> path_to_fid(h.paths.size(), -1);
				for (size_t pid = 0; pid < h.paths.size(); ++pid)
				{
					if (const auto it = m.path_to_file.find(prefix + h.paths[pid]); it != m.path_to_file.end())
					{
						const uint32_t fid = it->second;
						path_to_fid[pid] = static_cast<int32_t>(fid);
						if (pid < h.churn.size())
						{
							auto& fr = m.files[fid];
							fr.commits += h.churn[pid].commits;
							fr.recent_commits_90d += h.churn[pid].recent_commits_90d;
							fr.churn_lines += h.churn[pid].added + h.churn[pid].removed;
							fr.last_commit_day = std::max(fr.last_commit_day, h.churn[pid].last_day);
							m.max_file_churn = std::max(m.max_file_churn, fr.churn_lines);
						}
						if (pid < h.sum_of_coupling.size()) m.files[fid].sum_of_coupling += h.sum_of_coupling[pid];
					}
				}
				for (const auto& tc : h.temporal_couples)
				{
					if (tc.path_a < path_to_fid.size() && tc.path_b < path_to_fid.size() &&
					    path_to_fid[tc.path_a] >= 0 && path_to_fid[tc.path_b] >= 0)
					{
						const uint32_t fa = static_cast<uint32_t>(path_to_fid[tc.path_a]);
						const uint32_t fb = static_cast<uint32_t>(path_to_fid[tc.path_b]);
						global_temporal.push_back({fa, {fb, tc.strength}});
						const auto dir_of = [](const std::string_view rp)
						{
							const auto sl = rp.rfind('/');
							return sl == std::string_view::npos ? std::string_view{} : rp.substr(0, sl);
						};
						const bool cross = core::icmp(dir_of(m.files[fa].rel_path), dir_of(m.files[fb].rel_path)) != 0;
						m.temporal_couples.push_back({fa, fb, tc.shared_commits, tc.strength, cross});
					}
				}

				for (const auto& c : h.commits)
				{
					if (c.day == 0) continue;
					const size_t di = ensure_day(c.day);
					auto& td = m.days[di];
					td.from_git = true;
					++td.commits;
					td.added += c.total_added;
					td.removed += c.total_removed;
					td.commit_refs.push_back({static_cast<int16_t>(ri), r.name, c.hash, c.author, c.subject,
					                          c.total_added, c.total_removed, c.touch_count});

					for (uint32_t ti = 0; ti < c.touch_count; ++ti)
					{
						const auto pid = h.touches[c.first_touch + ti].path_id;
						if (pid < path_to_fid.size() && path_to_fid[pid] >= 0)
						{
							const auto fid = static_cast<uint32_t>(path_to_fid[pid]);
							if (day_file_sets[di].insert(fid).second)
							{
								td.file_ids.push_back(fid);
								++td.category_touches[static_cast<size_t>(m.files[fid].cat)];
								m.file_days[fid].push_back(c.day);
							}
						}
					}
				}

				for (const auto& b : h.bursts)
				{
					m.bursts.push_back({b.first_day, b.last_day, b.commits, b.files_touched, b.added, b.removed,
					                    req.repos.size() > 1 ? std::format("{}: {}", r.name, b.label) : b.label, r.name,
					                    static_cast<int16_t>(ri), b.oldest_hash, b.newest_hash});
				}
			}

			if (m.days.empty())
			{
				for (uint32_t fid = 0; fid < static_cast<uint32_t>(m.files.size()); ++fid)
				{
					const uint32_t day = m.files[fid].modified_day;
					if (day == 0) continue;
					const size_t di = ensure_day(day);
					auto& td = m.days[di];
					if (day_file_sets[di].insert(fid).second)
					{
						td.file_ids.push_back(fid);
						++td.category_touches[static_cast<size_t>(m.files[fid].cat)];
						m.file_days[fid].push_back(day);
					}
				}
			}

			std::ranges::sort(m.days, [](const timeline_day& a, const timeline_day& b) { return a.day > b.day; });
			std::ranges::sort(m.bursts, [](const timeline_burst& a, const timeline_burst& b)
			{ return a.last_day > b.last_day; });
			for (const auto& d : m.days)
			{
				const int64_t score = d.from_git ? (d.added + d.removed + static_cast<int64_t>(d.commits) * 15)
				                                 : static_cast<int64_t>(d.file_ids.size());
				m.max_day_churn = std::max(m.max_day_churn, score);
			}
			for (auto& days : m.file_days)
			{
				std::ranges::sort(days, std::greater<>{});
				days.erase(std::unique(days.begin(), days.end()), days.end());
			}
			return global_temporal;
		}
	}

	model_ptr build_model(const build_request& req)
	{
		auto m = std::make_shared<model>();
		m->root_path = req.root_path;
		m->root_name = req.root_name;
		m->today = req.today ? req.today : code::today_day();

		std::vector<std::string> repo_prefixes;
		populate_file_table(*m, req, repo_prefixes);
		const auto global_temporal = overlay_git_and_timeline(*m, req, repo_prefixes);

		// 4. Build graphs, Tarjan SCC cycles, Lakos NCCD, DSM, Change Briefings, Code Health, Treemap & Hotspots
		build_repos_graph(*m, req);
		mark_graph_cycles(m->repos_graph);
		build_targets_graph(*m, req);
		mark_graph_cycles(m->targets_graph);
		const auto raw_edges = build_includes_graph(*m, req);

		// The change briefing comes before Health and the treemap, which read its duplicate, blast-radius and
		// missing-twin flags
		m->changes = build_change_briefing(*m, req, raw_edges, global_temporal);

		// Compute duplicate_blocks consistently across the workspace (not only dirty files) so Health scores
		// stay identical on clean and dirty repos while capping work for mega-workspaces.
		{
			std::vector<uint32_t> dup_candidates;
			dup_candidates.reserve(m->files.size());
			for (uint32_t fid = 0; fid < static_cast<uint32_t>(m->files.size()); ++fid)
			{
				const auto& f = m->files[fid];
				if (!code::is_code_category(f.cat) || f.is_generated || f.bytes < 4096 || f.duplicate_blocks > 0)
					continue;
				dup_candidates.push_back(fid);
			}
			constexpr size_t max_dup_scan = 320;
			if (dup_candidates.size() > max_dup_scan)
			{
				std::ranges::partial_sort(dup_candidates, dup_candidates.begin() + max_dup_scan,
				                          [&](const uint32_t a, const uint32_t b)
				{
					const uint64_t sa = static_cast<uint64_t>(m->files[a].max_complexity) * 400u + m->files[a].bytes;
					const uint64_t sb = static_cast<uint64_t>(m->files[b].max_complexity) * 400u + m->files[b].bytes;
					return sa > sb;
				});
				dup_candidates.resize(max_dup_scan);
			}
			for (const uint32_t fid : dup_candidates)
				m->files[fid].duplicate_blocks = count_duplicate_blocks_impl(m->files[fid].path);
		}

		// Per-file Code Health [1.0..10.0], and the workspace's three ways: the mean, the mean by size - so a few
		// large files weigh what they hold - and the mean by recent churn, where the work and the risk are
		double health_sum = 0.0;
		double line_sum = 0.0;
		double line_weight = 0.0;
		double hot_sum = 0.0;
		double hot_weight = 0.0;
		uint32_t health_count = 0;
		for (uint32_t fid = 0; fid < static_cast<uint32_t>(m->files.size()); ++fid)
		{
			auto& f = m->files[fid];
			f.health_score = compute_file_health(f);
			if (!code::is_code_category(f.cat) || f.is_generated) continue;
			health_sum += f.health_score;
			++health_count;
			const auto bytes = static_cast<double>(std::max<uint64_t>(f.bytes, 1));
			line_sum += f.health_score * bytes;
			line_weight += bytes;
			const auto churn = static_cast<double>(f.churn_lines) + static_cast<double>(f.recent_commits_90d) * 50.0;
			if (churn > 0.0)
			{
				hot_sum += f.health_score * churn;
				hot_weight += churn;
			}
			if (m->worst_file < 0 || f.health_score < m->files[static_cast<size_t>(m->worst_file)].health_score)
				m->worst_file = static_cast<int32_t>(fid);
		}
		m->avg_health = health_count > 0 ? static_cast<float>(health_sum / static_cast<double>(health_count)) : 10.0f;
		m->line_weighted_health = line_weight > 0.0 ? static_cast<float>(line_sum / line_weight) : m->avg_health;
		m->hotspot_health = hot_weight > 0.0 ? static_cast<float>(hot_sum / hot_weight) : m->line_weighted_health;

		// Propagate final health_score into Change Briefing items & graphs, then build DSM and Treemap Arena
		for (auto& it : m->changes.items) it.health_score = m->files[it.file_id].health_score;
		for (auto& n : m->includes_graph.nodes)
			if (n.file_id >= 0) n.health_score = m->files[static_cast<size_t>(n.file_id)].health_score;
		for (auto& n : m->active_file_graph.nodes)
			if (n.file_id >= 0) n.health_score = m->files[static_cast<size_t>(n.file_id)].health_score;
		for (auto& n : m->changes.impact_graph.nodes)
			if (n.file_id >= 0) n.health_score = m->files[static_cast<size_t>(n.file_id)].health_score;

		build_dsm(*m, raw_edges);
		build_treemap_arena(*m);
		std::ranges::sort(m->temporal_couples, [](const temporal_pair& a, const temporal_pair& b) {
			return a.shared_commits > b.shared_commits ||
			       (a.shared_commits == b.shared_commits && a.strength > b.strength);
		});
		if (m->temporal_couples.size() > 128) m->temporal_couples.resize(128);
		m->raw_edges = std::move(raw_edges);

		// Decide whether workspace is predominantly non-C++ (for "Imports" vs "Includes" pill wording).
		const uint32_t cpp_files = m->category_counts[static_cast<size_t>(code::category::cpp_source)] +
		                           m->category_counts[static_cast<size_t>(code::category::cpp_header)];
		const uint32_t other_code_files = m->category_counts[static_cast<size_t>(code::category::rust)] +
		                                  m->category_counts[static_cast<size_t>(code::category::csharp)] +
		                                  m->category_counts[static_cast<size_t>(code::category::typescript)] +
		                                  m->category_counts[static_cast<size_t>(code::category::scripts)];
		m->predominantly_polyglot = other_code_files > cpp_files;

		// Hotspots: CodeScene-style Cognitive Complexity (X) × Normalized Churn (Y) — falling back to
		// Size (X) × Cognitive Complexity (Y) when git history is not yet loaded!
		const bool has_code_files =
			std::ranges::any_of(m->files, [](const file_record& f) { return code::is_code_category(f.cat); });
		const bool use_churn_y = m->total_commits > 0;

		uint64_t max_x_metric = 1;
		double max_y = 1.0;
		for (const auto& f : m->files)
		{
			if (has_code_files && !code::is_code_category(f.cat)) continue;
			const uint64_t x_val = use_churn_y ? std::max<uint64_t>(f.total_complexity, f.bytes / 256u) : f.bytes;
			max_x_metric = std::max(max_x_metric, x_val);
			const double raw_y = use_churn_y ? (f.commits > 0 ? static_cast<double>(f.churn_lines) + f.commits * 25.0
			                                                  : (f.git_code != 0 || f.in_review ? 20.0 : 0.0))
			                                 : static_cast<double>(f.max_complexity) * 4.0 +
			                                       static_cast<double>(f.total_complexity) +
			                                       (f.git_code != 0 || f.in_review ? 12.0 : 0.0);
			max_y = std::max(max_y, raw_y);
		}
		const double log_max_x = std::log1p(static_cast<double>(max_x_metric));
		const double log_max_y = std::log1p(max_y);

		std::vector<hotspot_point> pts;
		pts.reserve(m->files.size());
		for (uint32_t fid = 0; fid < static_cast<uint32_t>(m->files.size()); ++fid)
		{
			const auto& f = m->files[fid];
			if (has_code_files && !code::is_code_category(f.cat)) continue;
			if (f.is_generated || (f.bytes == 0 && f.commits == 0)) continue;
			const uint64_t x_val = use_churn_y ? std::max<uint64_t>(f.total_complexity, f.bytes / 256u) : f.bytes;
			const float xn = static_cast<float>(
				std::clamp(std::log1p(static_cast<double>(x_val)) / log_max_x, 0.0, 1.0));
			const double raw_y = use_churn_y ? (f.commits > 0 ? static_cast<double>(f.churn_lines) + f.commits * 25.0
			                                                  : (f.git_code != 0 || f.in_review ? 20.0 : 0.0))
			                                 : static_cast<double>(f.max_complexity) * 4.0 +
			                                       static_cast<double>(f.total_complexity) +
			                                       (f.git_code != 0 || f.in_review ? 12.0 : 0.0);
			const float yn = static_cast<float>(std::clamp(std::log1p(raw_y) / log_max_y, 0.0, 1.0));
			const double health_weight = 0.5 + (10.0 - static_cast<double>(f.health_score)) * 0.18;
			const double test_scale = f.is_test ? 0.30 : 1.0;
			const double risk_boost = (f.findings > 0 ? 1.25 : 1.0) * (f.in_cycle ? 1.15 : 1.0);
			const double score = (0.35 + xn) * (0.15 + yn) * health_weight * test_scale * risk_boost;
			pts.push_back({fid, xn, yn, score});
		}
		constexpr size_t max_hotspots = 400;
		if (pts.size() > max_hotspots)
		{
			std::ranges::partial_sort(pts, pts.begin() + max_hotspots,
			                          [](const hotspot_point& a, const hotspot_point& b) { return a.score > b.score; });
			pts.resize(max_hotspots);
		}
		else
		{
			std::ranges::sort(pts, [](const hotspot_point& a, const hotspot_point& b) { return a.score > b.score; });
		}
		m->hotspots = std::move(pts);

		return m;
	}

	std::vector<treemap_tile> layout_treemap(const model& m, const uint32_t root_node, const core::recti bounds,
	                                         const int header_height, const int min_tile_px)
	{
		std::vector<treemap_tile> tiles;
		if (root_node >= m.tree.size() || bounds.width() < min_tile_px || bounds.height() < min_tile_px) return tiles;

		const auto& root = m.tree[root_node];
		if (root.child_count == 0)
		{
			tiles.push_back({root_node, root.file_id, bounds, false});
			return tiles;
		}

		std::vector<uint32_t> children;
		children.reserve(root.child_count);
		for (uint32_t i = 0; i < root.child_count; ++i) children.push_back(root.first_child + i);
		squarify_children(m, children, bounds, header_height, min_tile_px, tiles);
		return tiles;
	}

	void collect_subtree_files(const model& m, const uint32_t node_index, std::vector<uint32_t>& out)
	{
		if (node_index >= m.tree.size()) return;
		std::vector<uint32_t> stack{node_index};
		while (!stack.empty())
		{
			const uint32_t idx = stack.back();
			stack.pop_back();
			const auto& n = m.tree[idx];
			if (n.file_id >= 0) out.push_back(static_cast<uint32_t>(n.file_id));
			else
			{
				for (uint32_t k = 0; k < n.child_count; ++k) stack.push_back(n.first_child + k);
			}
		}
	}

	uint16_t count_duplicate_blocks(const core::file_path& path)
	{
		return count_duplicate_blocks_impl(path);
	}

	std::vector<duplicate_block_location> find_duplicate_blocks(const core::file_path& path, const size_t max_results)
	{
		return find_duplicate_blocks_impl(path, max_results, nullptr);
	}

	health_breakdown compute_health_breakdown(const file_record& f) noexcept
	{
		return compute_health_breakdown_impl(f);
	}
}
