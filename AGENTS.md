# Rethinkify

Rethinkify is a very fast and simple code browser, for reading code and for looking quickly through the changes an AI
agent proposes. Weigh a feature against [that aim](docs/design.md) before adding it. It is C17 (`rt_`) for Windows,
Linux and macOS, on libdesktop's views, `sys` and `web`. The workspace's shared rules are in [dd's docs](../dd/README.md).

## Commands

Run from the repository root: `.\dd.ps1 <command>` in PowerShell on Windows, `./dd <command>` on Linux and macOS.

| Task | Command |
| --- | --- |
| Build | `.\dd.ps1 build` (both); `.\dd.ps1 debug` or `.\dd.ps1 release` (one) |
| Headless tests | `.\dd.ps1 test-debug`, `.\dd.ps1 test-release`, or `.\dd.ps1 test` (both); `-L unit` skips sessions |
| One suite | `.\dd.ps1 test-debug -R '^rethinkify-doc$'`; anchoring excludes `rethinkify-docview` |
| One case | `.\build\debug\rethinkify_testsd.exe doc.should_insert_single_chars` |
| List Debug cases | `.\build\debug\rethinkify_testsd.exe --list` (each name is `suite.case`) |
| Sanitizers | `.\dd.ps1 asan` (ASan; also UBSan on Linux); e.g. `.\dd.ps1 asan -R '^rethinkify-search$'` |
| Format | `.\dd.ps1 fmt` (formats `src` only) |
| Run | `.\dd.ps1 run` or `.\dd.ps1 run -gpu`; accepts a folder or file and defaults to Release on the CPU |
| Static analysis | `pwsh ..\tools\analyze.ps1 -Project rethinkify` (`-Tidy` adds clang-tidy), after a Debug build |
| Check the icon font and art | `python tools/subset_icons.py --check`; `python tools/generate_icon.py --check` |
| Remove build folders / import MSVC | `.\dd.ps1 clean`; `. .\dd.ps1 env` |

**Private test runs.** Audit selectors before launch. For isolated non-native checks, use exact case names, a private
working directory and `TEMP`/`TMP`, and direct `--out` there; don't launch the desktop app, real watcher or reporter.
Write only in the case's scratch folder. Use fakes for settings, registry, clipboard and network; never touch the
user's state or send a crash report.

**Windows ASan.** Prefer audited CTest selectors through `.\dd.ps1 asan`. Even `--list` launches the binary:
`build\asan\rethinkify_testsd.exe` is not the Debug runner. Before a direct invocation, dot-source `. .\dd.ps1 env`
in that process, verify the preset and executable imports, and confirm every imported DLL resolves in private staging
or on the host, including `clang_rt.asan_dynamic-x86_64.dll` from the same toolset on x64. Use
`ASAN_OPTIONS=halt_on_error=1`; stop on loader or sanitizer failure. No runtime downloads, global PATH edits or
repo-wide DLL copies.

## Layout

- [The module map](docs/design.md#the-parts) owns the source layout; [packaging](docs/deployment.md#building-the-packages)
  owns the installers. Regenerate art and the font (`src/res/icons.ttf` from `src/rt_icons.h`) by hand, not in the build.
- **Output:** `exe\rethinkify-64.exe` (`exe\rethinkify-64d.exe` for Debug), `exe/rethinkify-64` on Linux, and
  `exe/rethinkify-64.app` on macOS. The `rethinkify_tests` runner backs CTest's `rethinkify-<suite>` tests
  (`rethinkify-mcp-unit` for `mcp`); [session tests](docs/mcp.md#testing) are separate.

## Rules

- **One state:** the UI thread owns `rt_app`, reached through `rt_state()`; see [Data](docs/design.md#data).
- **Jobs:** use each kind's strand and `rt_input` snapshots; handlers named by `rt_main_job_done_of` free stale
  blocks ([thread hand-off](docs/design.md#threads)).
- **Repaint:** mark changes with `rt_flow_invalidate` so `rt_ui_sync` writes the marked views once; give a new view
  its own action-code range in `enum rt_action` ([the parts](docs/design.md#the-parts)).
- **Commands:** add an `rt_cmd_index` entry and update `RT_CMD_COUNT`; add the matching `rt_cmd_rows` row and tier,
  cases in `command_enabled`, `command_checked`, `disabled_reason_of` and `run_command`, and any `src/rt_menu.c` entry.
- **Seams:** tests install fakes with `rt_seams_set`; pass arguments as a list, never a shell, when capturing a
  program's output, and launch project commands only in an external console
  ([processes](docs/design.md#git-and-other-programs)).
- **Text:** positions are UTF-8 byte offsets in `txt_buffer`; an edit is one undo step between `txt_group_begin` and
  `txt_group_end` ([Documents and undo](docs/design.md#documents-and-undo)).
- **Suites:** put cases in `tests/<suite>_tests.c`, register them in `CMakeLists.txt` (`add_executable` and
  `rethinkify_suites`) and `tests/rethinkify_tests_main.c` (`suites`), and use `tests/rt_test_support.h` for fixtures.

## Boundaries

- **Always:** keep [MCP](docs/mcp.md) in sync with `rt_cmd_rows` and `rt_mcp_tool_table`, and [review](docs/review.md)
  with `src/rt_review.h`; allocate through `rt_alloc()` and release packed blocks with `rt_block_free`.
- **Ask first:** moving the libdesktop pin (`cmake/dd-dependencies.json`); changing a settings key
  (`src/rt_settings.c`), an MCP tool's name or schema, a command's tier, or what a crash report holds
  (`src/rt_updates.c`).
- **Never:** run git writes; use the read-only `rt_git_*_arguments` builders (`--no-optional-locks`, fsmonitor off).
- **Never:** read live UI state from a job or wait for a process, a large read or the network on the UI thread.
  Snapshot the input and start a job instead.
- **Never:** call `malloc` or `free` (`alloc-sites` enforces this), or edit vendored `include/dd.h`
  ([change the master in dd](../dd/docs/dd-h.md#changing-it)).

## Before finishing

1. Build: `.\dd.ps1 build`. Warnings are errors ([C rules](../dd/docs/c.md#warnings)).
2. Test what the change touches: `.\dd.ps1 test-debug -R '^rethinkify-<suite>$'`; then `.\dd.ps1 test`.
3. Format: `.\dd.ps1 fmt`.
4. A command, tool or tier changed: pass `rethinkify-cmd`, `rethinkify-mcp-unit`, `rethinkify-agent` and `rethinkify-mcp`
   (the last two need Python 3.9+). Threads or memory changed: `.\dd.ps1 asan`. Icons changed: run both icon checks.
5. Report the commands you ran, what failed, and the platforms you did not check. CI builds Windows Release only,
   without the sanitizers.

## Documents

| Read | When |
| --- | --- |
| [Design](docs/design.md), [apps](../dd/docs/apps.md#the-design-in-brief) | Architecture, views and commands |
| [Review](docs/review.md) | The queue, marks, notes and the checkpoint |
| [MCP](docs/mcp.md), [libdesktop agent mode](../libdesktop/docs/mcp.md) | Tools, permissions and agent tests |
| [Deployment](docs/deployment.md) | Packages, releases, updates and crash reports |
| [Memory](../dd/docs/memory.md#the-rules), [threads](../dd/docs/threads.md#the-rules) | Ownership, jobs and posts |
| [Testing](../dd/docs/testing.md#what-a-test-may-touch), [build](../dd/docs/build.md) | Tests, CMake, presets and pins |
| [Applications in C](../dd/docs/c.md#applications-in-c) | C conventions |
