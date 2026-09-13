# Rethinkify MCP server

`rethinkify-64 -mcp [<file>|<folder>]` serves Rethinkify over the Model Context Protocol (MCP)
on stdin and stdout so an agent can read the same review a person reads - every file changed
since the checkpoint, what in it needs eyes, the notes written for it - open large polyglot
workspaces and files, navigate symbols and reverse-indexed references, inspect Explore's maps,
impact graphs, dependency matrices, hotspots and trends, run closed-loop `change_briefing` and
`code_quality` checks, read and edit documents through undo, search across files, list the
projects the folder holds, read git status, and run any UI command. The shared protocol, switches, generic
window tools, `-tool:` mode and Python client belong to
[libdesktop's docs/mcp.md](https://github.com/ZacWalk/libdesktop/blob/main/docs/mcp.md).

## Configuration

Register `rethinkify-64.exe` (or `./exe/rethinkify-64` on Linux/macOS) as a stdio MCP server.
Optionally pass a workspace folder as the last argument in `args`.

**VS Code (`.vscode/mcp.json`):**

```json
{
  "servers": {
    "rethinkify": {
      "type": "stdio",
      "command": "C:\\path\\to\\rethinkify-64.exe",
      "args": ["-mcp", "-mcp-allow:write,capture", "${workspaceFolder}"]
    }
  }
}
```

**GitHub Copilot CLI (`%USERPROFILE%\.copilot\mcp-config.json`), Claude Desktop or Cursor:**

```json
{
  "mcpServers": {
    "rethinkify": {
      "type": "stdio",
      "command": "C:\\path\\to\\rethinkify-64.exe",
      "args": ["-mcp", "-mcp-allow:write,capture", "C:\\path\\to\\workspace"]
    }
  }
}
```

By default the window runs out of sight, saves no configuration and leaves window
placement untouched. Pass `-mcp-ui:visible` to watch navigation and edits live on
the desktop.

## Permission tiers

| Tier | Allows in Rethinkify |
|------|---------------|
| (none) | `status`, `help`, `ui_state`, `ui_controls`, `command_list`, `command_run` (Explore, Sidebar Overview, navigation, the Review queue, checkpoints and notes, diff view, Navigate and Edit, search, git refresh), `open`, `document_read`, `search_files`, `symbols`, `references`, `explore_info`, `code_quality`, `change_briefing`, `review`, `projects`, `git_status`, `diagnostics`, `log_read` |
| `write` | `document_edit`, `ui_act`, `ui_input`, and commands that change files or touch the clipboard (`file_save`, `file_save_all`, `file_rename`, `file_new_folder`, `edit_format_document`, `review_copy_prompt`, `edit_cut`/`copy`/`paste`) |
| `capture` | `screenshot` |
| `network` | `review_check_dependencies_online` (asking crates.io, npm, PyPI and NuGet about new dependencies), `help_check_updates` (asking GitHub for the latest stable release) and `help_send_crash_reports` (whether crash reports go to diffractor.com) |
| `launch` | `file_reveal` (Explorer/Finder), `help_new_version` (the release downloads) and `project_run` / `project_build` / `project_test` / `project_console` (a console window in the document's project) |
| Refused | `app_exit` (left to a user watching `-mcp-ui:visible`; close stdin to end the session) |

## Application tools

| Tool | Tier | Purpose |
|------|------|---------|
| `open` | `read` | Opens a file (with optional 1-based `line` and `column`) or a workspace folder, waiting for indexing and reverse-index build to settle |
| `document_read` | `read` | Reads 1-based `start_line`..`line_count` from the active buffer plus caret, selection, total lines and modified flag |
| `document_edit` | `write` | Replaces a 1-based line range (or inserts before `start_line`, or replaces the whole document) through undo, with optional `save` or `save_as` |
| `search_files` | `read` | Trigram-accelerated parallel search across all indexed workspace files returning matching files, lines, columns and snippets |
| `symbols` | `read` | Lists symbols in the active file (`scope="file"`) or across the workspace (`scope="workspace"`) with `line`, `end_line`, `lines`, `complexity`, and `max_nesting`; supports `sort` (`default`, `complexity`, `size`) and `query` |
| `references` | `read` | Reverse-index accelerated O(hits) lexical reference finder across the workspace (skipping comments and string literals), returning each hit with its enclosing declaration |
| `explore_info` | `read` | Returns polyglot category breakdown, Explore model stats (files, symbols, commits, import edges, Code Health by size, where it changes and on average, Lakos NCCD, Tarjan cycle count, DSM stats, hotspots) and optionally switches Explore open/closed, `lens` (`map`, `changes`, `dependencies`, `hotspots`, `trends`), `color` (`language`, `heat`, `health`, `git`, `findings`), `dep_scope` (`includes`, `file`, `repos`, `targets`, `dsm`), `changes_as_map`, or `filter_category` |
| `code_quality` | `read` | Whole-workspace, folder-prefix (`path_prefix`), or single-file (`path`) quality & architecture audit on clean or dirty repos: Code Health [1..10] with exact penalty attribution (`penalties` & `reasons`), Lakos NCCD, exact Tarjan SCC `cycles` (member file lists), `worst_files` (with `exclude_tests`/`exclude_generated`, `worst_fn`, `duplicate_blocks`), Complexity × Churn `hotspots`, workspace-wide `complex_functions` with line spans, `duplicated_files` (copy-paste debt), single-file `duplicate_locations` (`line_a`/`line_b`/`snippet`), git `temporal_couples`, and immediate subfolder/repo `folders` rollup |
| `change_briefing` | `read` | The impact of the changes since the checkpoint (or HEAD): risk-ordered changed files (role, `+`/`−`, complexity added, findings, Cognitive Complexity, max nesting, Code Health, $C_a$/$C_e$/Instability $I$, cycle membership, duplicate blocks, test pairing, reviewed state), 1-hop untouched blast-radius files, git temporal co-change warnings, workspace NCCD/cycles/health, and top lowest-health hotspots; optional `mark_reviewed` toggles a file's reviewed state |
| `review` | `read` | The review queue: each file changed since the checkpoint with its `group` (`needs_eyes`, `skim`, `reviewed`), line counts, `complexity_delta`, the `functions` it changed and its `findings` (`kind`, `severity`, 1-based `line`, `message`, `evidence`), and the notes. `action=checkpoint` sets a checkpoint, `clear_checkpoint` goes back to HEAD, `mark_reviewed` marks `path`, `note` adds a note (`path`, `line`, `text`), and `prompt` returns the prompt Copy as Prompt makes; `refresh=true` reads git's status and the changes again first |
| `projects` | `read` | The projects the folder's manifests describe - dd, just, make, CMake, Cargo, .NET, Node, Python - each with its folder and the console commands that run, build and test it |
| `git_status` | `read` | Returns read-only git status for every repository in the open workspace (branch, ahead/behind, modified and untracked files) |

`ui_state` reports `folder`, `document`, `modified`, `view` (`text`, `explore`, `markdown`,
`csv`, `hex`, `changes`, `compare with disk`), `mode` (`navigate`, `edit`), `panel` (`files`,
`search`, `review`), `search`, `keyboard`, `repository`, `project`, `projects`, `baseline`
(`HEAD` or the checkpoint), `review_left`, `notes`, `zoom`, `full_screen`, `sidebar_overview`,
`sidebar_filter`, `sticky_scope`, `explore_lens`, `explore_color` and `explore_folder`, the
folder Explore's map is zoomed into.

## Example workflows

**Orient on a large C++ repository:**

1. Call `open` on the repository root, then `explore_info` with `open=true, lens="map", color="heat"`.
2. Call `symbols` (`scope="workspace", query="AVCodecContext"`) and `references` (`symbol="avcodec_open2"`) to locate definitions and every caller with its enclosing function.
3. Switch to `explore_info` with `lens="dependencies", dep_scope="file"` after opening a header to inspect its 1-hop incoming includers and outgoing `#include`s.

**Closed-loop AI agent self-check after editing code:**

1. Call `review` to see what the review finds in the change - weakened or skipped tests, swallowed errors, complexity added, copies, unresolved includes, new dependencies - and fix what it flags before handing over.
2. Call `change_briefing` to inspect untouched 1-hop blast-radius callers, any Tarjan dependency cycles, duplicate code blocks and missing tests, and `explore_info` (`open=true, lens="changes"`) with `screenshot` to see the Causal Change Impact Graph.
3. Once a person has reviewed the turn, `review` with `action=prompt` gives back their notes and the findings left; `action=checkpoint` starts the next turn from there.

## Testing

```powershell
.\dd.ps1 test -L headless               # runs rethinkify.unit, rethinkify-agent and rethinkify-mcp
```

`rethinkify-agent` runs libdesktop's smoke test and `rethinkify-mcp`
([tools/test_mcp_session.py](../tools/test_mcp_session.py)) exercises `open`,
`document_read`, `document_edit`, `search_files`, `symbols`, `references`, `explore_info`,
`change_briefing`, `code_quality`, `review` (on a git repository it makes: a finding, a note,
the prompt, a checkpoint and the turn after it), `projects`, `git_status` and view toggles
headlessly.
