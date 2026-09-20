# Rethinkify's MCP server

`rethinkify-64 -mcp [<folder>|<file>]` serves Rethinkify over the Model Context Protocol on standard input and output,
so that an agent reads the review a person reads: every file changed since HEAD or the checkpoint, what in it needs
eyes, and the notes written for it. In the same session it opens a workspace or a file, reads and edits the document
through undo, searches the files, lists symbols, finds C and C++ references, reads git's status and the projects the
folder holds, and reads Explore's measures of the code. The session itself - its switches and tiers, the generic
window tools, `-tool:` for a single call and the Python client - is libdesktop's, in
[libdesktop's docs/mcp.md](../../libdesktop/docs/mcp.md). Start with `status`, then `help`.

## Configuration

Register the executable as a stdio server: `exe\rethinkify-64.exe` on Windows (`exe\rethinkify-64d.exe` from a Debug
build), `exe/rethinkify-64` on Linux, and the program inside `exe/rethinkify-64.app` on macOS. The last argument names
the workspace:

- A folder opens as the workspace.
- A file opens in the nearest folder above it that holds `.git`, `CMakePresets.json`, `CMakeUserPresets.json`,
  `CMakeLists.txt` or `Cargo.toml`, or else in the folder that holds it.
- With no path, the workspace is the working directory the client starts the server in.

VS Code reads a workspace's `.vscode/mcp.json`, under `servers`:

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

GitHub Copilot reads `%USERPROFILE%\.copilot\mcp-config.json`; it, Claude Desktop and Cursor take the entry under
`mcpServers`:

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

The window is out of sight unless `-mcp-ui:visible` puts it on the desktop to watch. A session starts on the path it
is given, never on the user's last folder or document, and ignores the saved window placement. It reads the user's
settings and keeps what it changes in its own memory. It looks for no new release and sends no crash report.

## Permission tiers

A session reads by default, and `-mcp-allow:` grants the rest
([libdesktop's tiers](../../libdesktop/docs/mcp.md#what-a-session-may-do)):

| Tier | Allows in Rethinkify |
|------|----------------------|
| (none) | libdesktop's reading tools - `status`, `diagnostics`, `help`, `list_windows`, `snapshot`, `wait_until_idle`, `log_read`, `job_wait` and `job_cancel` - and every application tool but `document_edit` |
| `write` | `document_edit`; the acting tools - `act`, `press`, `set_text`, `run_command`, `keys`, `type_text`, `resize_window` and `window_command`; saving a screenshot to a file; the commands that change files (`file_save`, `file_save_as`, `file_save_all`, `edit_format_document`) or use the clipboard (`edit_cut`, `edit_copy`, `edit_paste`, `file_copy_path`, `file_copy_relative_path`, `review_copy_prompt`); and `help_run_tests`, which is never enabled, since the tests run in the separate `rethinkify_tests` program |
| `capture` | `screenshot` |
| `network` | `review_check_dependencies_online`, which asks crates.io, npm, PyPI and NuGet about new dependencies; `help_check_updates`, which asks GitHub for a newer release; and `help_send_crash_reports`, which decides whether crash reports go to diffractor.com |
| `launch` | `file_reveal` (the system's file browser), `help_new_version` (release downloads in the browser), and `project_console` (a blank console in the selected folder, a file's parent or the workspace root) |
| Refused | `app_exit`, which would end the session: closing standard input ends it |

Every other command needs no tier of its own, but each way to run a command - `run_command`, `press`, `keys` and
`act` - needs `write`. `review` and `change_briefing` need no tier, though they change the run's review - `review` its
checkpoint, notes and reviewed marks, `change_briefing` its reviewed marks - in memory alone, never on disk or in git,
so neither carries the read-only annotation.

## Application tools

Each tool's description and input schema, from `tools/list`, are its reference, and the session refuses an argument
of the wrong type, outside its schema's bounds or not among its choices. Every tool needs the window: a `-tool:` call
opens it, out of sight, when it runs. `open`,
`document_edit` and `search_files` are refused while a dialog or a menu holds the window.

| Tool | Tier | Takes | Answers |
|------|------|-------|---------|
| `open` | read | `path`, the full path of a file or folder; `line` and `column`, 1-based, for a file; `wait_s` (15, at most 60) | Opens the folder as the workspace, or the file at the line and column, and answers with [the view](#the-view) and `settled` once nothing has been busy for 150 ms, or when `wait_s` runs out |
| `document_read` | read | `start_line` (1) and `line_count` (200, at most 2000) | The active document's lines as `text`, with `path`, `total_lines`, `start_line`, `end_line`, `modified`, `read_only`, `cursor` and the `selection` when there is one |
| `document_edit` | write | `text`; `start_line` and `end_line`, 1-based and inclusive: an `end_line` one less than `start_line` inserts, and no range replaces the whole document; `save`, or `save_as` with a full path | Makes the edit one undo step, saves when asked, and answers `total_lines`, `modified`, `saved` and `path`. A read-only document, a range outside the document, `save` for a document with no path on disk, and a `save_as` path that cannot be saved to fail before anything changes. Once the edit is made the call succeeds: a save that then fails, or waits on the window's overwrite question because the file changed on disk, answers `saved` false and says why in the text, so a retry must not repeat the edit. Save As lists the folder again |
| `search_files` | read | `query`; `limit` (100, at most 1000); `wait_s` (15, at most 60) | Shows the Search panel, waits for the folder's listing and the search ([how it searches](design.md#search-in-files)), and answers `query`, `settled`, `total` and the `matches`, each with `file`, `line`, `column` and `text` |
| `symbols` | read | `scope`: `file` (the default) or `workspace`; `query`, a case-insensitive part of a name or a scope; `sort`: `default`, `complexity` or `size`; `limit` (100, at most 1000) | `total` and the symbols, each with `name`, `scope`, `kind`, `file`, `line`, `end_line`, `lines`, `column`, `complexity` (Cognitive Complexity) and `max_nesting`. Both scopes use open files as edited: the call waits, up to 15 s, until the open documents' latest edits are parsed. A Markdown file lists its headings ([the indexes](design.md#the-indexes-and-navigation)) |
| `references` | read | `symbol`; `limit` (100, at most 500) | The uses of a C or C++ identifier outside comments and strings, the active file's and its repository's first: `symbol`, `total`, `limit_reached` and the `matches`, each with `file`, `line`, `column`, `enclosing` and `text` |
| `git_status` | read | `refresh`, to read git's status again | Each repository's `name`, `path`, `git`, `status_known`, `branch`, `upstream`, `ahead`, `behind`, `changed`, `untracked` and `files`, each with `path`, `code`, `added` and `removed` (-1 when unknown), waiting up to 15 s for git |
| `review` | read | `action`: `list` (the default), `checkpoint`, `clear_checkpoint`, `mark_reviewed` (which marks a `path` the list gives as reviewed), `note` (with `path`, `line` and `text`) or `prompt`; `refresh`, to read git's status and the changes again | The review ([its levels and signals](review.md#levels-and-the-queue), [its design](design.md#review-checkpoint-and-changes)), waiting up to 30 s for it, the checkpoint and git: `baseline`, `since_checkpoint`, the `files` - each with `path`, `rel_path`, `group` (`needs_eyes`, `skim` or `reviewed`), `code`, `added`, `removed`, `complexity_delta`, `test`, `binary`, its `findings` and the `functions` it changed - the `notes`, and how many files are `left`. `prompt` answers with the prompt Copy as Prompt makes |
| `projects` | read | Nothing | The projects found in the folder, detecting them when there are none and waiting up to 15 s: each a dd, just, make, CMake, Cargo, .NET, Node or Python project with its `name`, `kind`, `folder`, `repository`, `detail`, its `run`, `build` and `test` commands, `needs_msvc`, and `document`, true for the active document's project |
| `explore_info` | read | `open`, which shows or hides the agent analysis view; `lens`: `map`, `changes`, `dependencies`, `hotspots` or `trends`; `color`: `language`, `heat`, `health`, `git` or `findings`; `dep_scope`: `includes`, `file`, `repos`, `targets` or `dsm`; `changes_as_map`, which shows the Changes lens as a map instead of a graph; `filter_category`, the sidebar's filter - `cpp_source`, `cpp_header`, `rust`, `csharp`, `typescript`, `build`, `docs`, `scripts`, `data`, `other`, or `clear` | Explore's state and the workspace's measures ([Explore](design.md#explore-and-history)): the files and bytes by category; and from the model, the lens and scope, the graph's nodes and edges, the DSM, NCCD, the cycles, Code Health three ways, the changed files and their blast radius, and its counts of files, symbols, commits, include edges, days and hotspots. It waits up to 15 s while the model or the index is being built |
| `change_briefing` | read | `max_files` (40, from 1 to 200); `mark_reviewed`, the full path of a file whose reviewed mark it turns over | The changes since the `baseline` - the review's files, or the files git's status names until there is a review - building the model when there is none and waiting up to 15 s for it: the totals; the workspace's health, NCCD and cycles; the changed files ordered by risk, each with its role, lines, complexity, nesting, Code Health, coupling, cycle, copies, test, findings and reviewed mark; the `blast_radius`, the unchanged files that include a changed one; the `temporal_warnings`, at most 8, each a changed file whose partner in git's history - changed with it in half the commits or more - is left unchanged; and up to 10 code files of health below 8.5 |
| `code_quality` | read | `path`, one file by its full path, its path in the workspace or its name; or `path_prefix`, a folder of the workspace; `exclude_tests` and `exclude_generated` (both true); `limit` (15, from 1 to 50) | Waiting up to 15 s for the model, the index and git's history. For the workspace: its health, NCCD, the cycles with their files, the worst files with their penalties, the hotspots, the functions of Cognitive Complexity 10 or more, the files that change together, the folders and the duplicated files. For one file: its health, penalties, coupling, imports, dependents, the files that change with it, its complex functions and where it repeats itself. A path that names no file of the workspace fails |

`search_files`, `review`, `change_briefing` and `code_quality` wait in one of eight places; when all eight are taken,
they answer "Too many of these calls are waiting: wait_until_idle, then try again."

## The view

`status` adds the view to libdesktop's answer, `open` answers with it, and the acting tools answer with it once they
have acted:

| Field | What it holds |
|-------|---------------|
| `folder` | The workspace folder |
| `document`, `modified` | The active document's path, null when there is none, and whether it holds unsaved edits |
| `view` | `text`, `history`, `explore`, `markdown`, `csv`, `hex`, `folder changes`, `changes` or `compare with disk` |
| `mode` | `navigate` or `edit` |
| `panel` | `files`, `search` or `review` |
| `search` | The search's text, while the Search panel shows |
| `keyboard` | What has the keyboard: `editor`, `folder browser`, `search panel`, `review queue`, `address box`, `changes` or `explore` |
| `repository`, `project` | The document's repository and project, when it has them |
| `projects` | How many projects the folder holds |
| `baseline` | The review baseline: `HEAD` or the checkpoint's label |
| `review_left`, `notes` | Files left in the loaded review (zero before the first review), and notes written |
| `zoom`, `full_screen` | The text's size as a percentage of its default, and whether the window fills the screen |
| `sidebar_overview`, `sidebar_filter` | The overview is always false. The filter is present when set |
| `explore_lens`, `explore_color`, `explore_folder` | While Explore shows: its lens, what its colours show, and the folder its map is zoomed into, when it is zoomed |
| `sticky_scope` | The scope the editor holds at its top, when there is one |

The view's text adds how many files are left to review since the baseline, and the status bar's message when it holds
one.

`status` and `wait_until_idle` name what is busy: indexing the folder, loading the document, formatting the document,
indexing C/C++ symbols and reverse index, building Explore model, reading git's status, reading git commit history,
reading the changes for the review, setting the checkpoint, reading the trends from history, checking new dependencies
online, reading the file on disk to compare, reading the file's changes against the baseline, loading commit
details and searching the files.

`mode` stays `navigate` when a document shows a diff. Use `press` in the `status` view with `Markers`, `Inline`
or `Side by side`, then `wait_until_idle` before inspecting the result. A clean file keeps its normal view.
`Edit` shows source with margin markers and hides the layout buttons. The automatic Git comparison uses HEAD
even when `baseline` names a review checkpoint.

`view_history` (`F4`) switches between Navigate and History. The History views are `commits`, `changed-files`
and `patch`. Run `view_refresh_folder` (`F5`) after external changes and wait for idle before reading results.

## Examples

Orient on a repository - Rethinkify's own, here:

1. `open` the repository's folder, then `explore_info` with `open=true, lens="map", color="heat"`.
2. `symbols` with `scope="workspace", query="rt_app"`, and `references` with `symbol="rt_state"`: where each is
   declared, and every use with the function around it.
3. `open` `src/rt_app.h` by its full path, then `explore_info` with `lens="dependencies", dep_scope="file"`: the files
   it includes and the files that include it.

Check a change before handing it over:

1. `review` lists what the review finds in the change - weakened or skipped tests, swallowed errors, complexity added,
   copies, unresolved includes, new dependencies. Fix what it flags.
2. `change_briefing` gives the unchanged files that include a changed one, the cycles, the copies and the missing
   tests; `explore_info` with `open=true, lens="changes"`, then `screenshot`, pictures the change's impact.
3. Once a person has reviewed the turn, `review` with `action="prompt"` answers with the prompt that carries their
   notes and the warnings and cautions left in the files not marked reviewed, and `action="checkpoint"` starts the
   next turn from there.

## Testing

`.\dd.ps1 test -L headless` runs the server's tests with the unit suites. The `rethinkify-mcp-unit` suite checks the
tool table: the twelve tools in order, their tiers and annotations, the arguments their schemas require and bound, and
the refusal while a dialog holds the window. Two tests run whole sessions on Python 3.9 or later:

- `rethinkify-agent`, libdesktop's smoke test ([libdesktop's tests](../../libdesktop/docs/mcp.md#tests)), opens the
  `docs` folder out of sight: it lists the tools, the windows and the views, reads the snapshot, takes a screenshot,
  reads the log and ends the session.
- `rethinkify-mcp`, [tools/test_mcp_session.py](../tools/test_mcp_session.py), makes a workspace of its own, with git
  repositories of its own where git is installed. Granted `write,capture`, it calls every application tool, and
  `press`, `keys`, `run_command`, `act`, `snapshot`, `screenshot`, `wait_until_idle` and `status`; a second session
  starts from another directory on a file.

On Linux the unit suites and `rethinkify-mcp` run on SDL's offscreen video driver, and on macOS on its dummy one, with
its dummy audio driver on both.
