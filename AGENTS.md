# AGENTS.md

dde is the editor for [dd](https://github.com/ZacWalk/dd) projects. [README.md](README.md) says what it does and how to build it; [docs/design.md](docs/design.md) says how it works — read it before a structural change and update it when you change high-level behaviour; [docs/cpp.md](docs/cpp.md) covers the C/C++ index.

## Non-negotiables

1. **Windows-only code lives in libdesktop.** This repository talks only to the `core::`, `platform::`, `render::` and `ui::` abstractions in `libdesktop/core.h`, `libdesktop/platform.h`, `libdesktop/render.h` and `libdesktop/ui.h`, from the shared [libdesktop](https://github.com/ZacWalk/libdesktop) repository. No `windows.h`, Win32 calls or types, `HWND`/`HDC` or Win32 constants here. A new OS capability goes into libdesktop first, under its own [AGENTS.md](https://github.com/ZacWalk/libdesktop/blob/main/AGENTS.md); then push it and move the pin in `cmake/dd-dependencies.json` (`.\dd.ps1 dep update libdesktop --ref <commit>`), or CI and a fresh clone build against the old revision. The other apps build against the same headers, so a signature change breaks them until they bump their own pins. Where dde follows a convention of the system's — its line endings, dd's name for the host — it asks `windows_host` in `util.h`, its one platform test; where Delete sends a file is `platform::wastebasket_name()`, and how a path is spelled is core's question (`core::windows_path_semantics`).
2. **Build with dd.** In PowerShell 7.4+, `.\dd.ps1 build debug`; `build` alone builds both configurations. dd builds no GUI target on Linux, so there the CMake presets build dde: `cmake --preset linux-debug`, then `cmake --build --preset linux-debug`. Change libdesktop in a sibling `..\libdesktop` checkout, which the build picks up ([README.md](README.md#building)). Add no other dependency.
3. **Run the gate.** `.\dd.ps1 test --label unit` builds both configurations and runs the `/test` suite through CTest without a window; CI runs the same, and on Linux `ctest --preset linux-debug -L unit` (and `linux-release`) does after building. `--label headless` (`-L headless`) adds `dde-agent`, an agent's session out of sight driven by libdesktop's `tools/agent_smoke.py`. Unfiltered `test` also starts the app for dd's desktop smoke check. Add a test for every behaviour you fix — `tests.cpp`, or `tests_cpp.cpp` for the index, the tool runner and the output parsers — and run libdesktop's suite after touching it.
4. **Optimise for small and fast.** This is the point of the project. No per-keystroke or per-paint allocation, no O(document) work for a local edit; prefer `string_view` and reusable buffers. Delete dead code rather than leaving it.
5. **Temporary files go in `tmp/`.**
6. **The address box's parts are libdesktop's.** The box, its session, list and popup, the prefix router, the breadcrumbs (`ui/completion_box.h`, `ui/completion.h`, `ui/breadcrumbs.h`) and the fuzzy matcher (`core/fuzzy.h`) serve other applications too: a change to how they behave goes into libdesktop, with its test there. What only dde needs — its providers, what a choice opens — belongs in `quick_open.*` or `app_bars.cpp`.
7. **git is only read.** dde runs three git commands, each from `workspace.cpp` with the same read-only prefix — `--no-optional-locks`, no file-system monitor, paths unquoted, and on a Windows drive under WSL Git for Windows' line endings — off the UI thread, for a folder with `.git`: `git::status_arguments`, `status`, and `git::numstat_arguments`, `diff HEAD --numstat` with no external diff or text conversion, which the status runner runs in turn; and `git::show_arguments`, `cat-file -p HEAD:<path>`, which Show Changes runs for the file asked about. Add no command that writes, and none that runs as text is typed.

## Conventions

- Modern C++ in `snake_case`. Convert Win32 Hungarian names (`nCrlfStyle`, `bClearModifiedFlag`) when you touch them; add no more.
- `.clang-format` is the layout: tabs, Allman braces, 120 columns. `.\dd.ps1 fmt` applies it to `src` (dd formats only `include`, `src` and `tests`), given clang-format on `PATH`, the only place dd looks; Visual Studio installs one in `VC\Tools\Llvm\x64\bin`. A hand-laid table — the command table, a run of one-line key dispatches, test data — is fenced with `// clang-format off` and `// clang-format on`.
- dde builds at `/W4` with no warnings in Debug and Release, and with GCC at `-Wall -Wextra` on Linux, and `.clang-tidy` names the bug-finding and performance checks the code is kept clean against; a deliberate exception is a `// NOLINTNEXTLINE(check): reason` above its line.
- Text coordinates are **UTF‑8 byte offsets**, never codepoints or columns. Step with `core::utf8_prev` / `core::utf8_next`; never `++`/`--` a byte index over text that may be non-ASCII.
- Views never repaint directly. Raise an `invalid::*` bit and let `platform::app::idle` coalesce the work. Live search is debounced by `app_state::frame_tick`, through `platform::set_frame_delay`.
- Off-thread work operates on a snapshot taken on the UI thread and never touches a live `document` or `index_item`.
- A `document` belongs to one view's event sink. The Output pane's document and view have their own, because routing their changes to the document pane would corrupt that pane's wrap cache.
- Comments explain *why*, in one line. Do not narrate what the next line does.

## Where things live

| Area | Files |
|---|---|
| Platform, drawing and shared UI | the separate **libdesktop** repository: `libdesktop/core.h`, `platform.h`, `render.h` and `ui.h` and their libraries — windowing, drawing, files, settings, clipboard, spell check, tasks and child processes, the widgets, the box with completions and breadcrumbs the address box is made of, the fuzzy matcher, the text buffer, the syntax highlighters and the document, Markdown, CSV, hex and list views |
| Application | `app.h`, `app.cpp` (main window, panes, splitters, document index, file operations, search, session, the workspace, dd integration, the Output pane), `app_state.h` (state and testable logic), `app_views.cpp` (the policy shared views ask for: message bar, Escape, zoom, the editor's and the Output pane's right-click menus), `app_changes.cpp` (a file's changes against HEAD in the document pane's place, and a document compared with its file on disk), `app_disk.cpp` (following the disk: the folder watcher, open documents whose files changed or went, and the tree, git status and C/C++ index brought up to date) |
| Bars and address box | `app_bars.cpp` (the title bar, the status bar, the address box's comings and goings, and the one key dispatcher), `quick_open.h`/`.cpp` (what the address box finds — files, commands, lines, symbols, text in the document, a folder's entries, recent folders, repositories — and `/index`), `icons.h` and `res/icons.ttf` (the bars' symbols, cut by `tools/subset_icons.py`) |
| Workspace | `workspace.h`/`.cpp` (the repositories in the folder, which holds a document, and what git says of each: the runner, the porcelain and numstat parsers, and the read-only command lines) |
| Changes | `diff.h`/`.cpp` (Myers' line diff, as the rows of a side-by-side view), `view_diff.h`/`.cpp` (the model a file's changes are worked out into, off the UI thread, and the view that draws them) |
| Commands | `commands.h`, `commands.cpp` (`command_def`, the `ui::command` each entry makes, its name, and lookup), `app_commands.cpp` (the command table, the menu builder, and what an agent's session is told: the commands, what is busy and what the window shows) |
| Text model | `document.h`, `document.cpp` (a `ui::text_buffer` with a path, encoding and line endings: load, save, JSON reformat, sort), `document_syntax.cpp` (which highlighter a document gets) |
| Document views | `view_base.h`, `view_text.h`, `view_doc.h`, `view_doc_edit.h`, `view_doc_readonly.h`, `view_doc_markdown.h`, `view_doc_csv.h` and `view_doc_hex.h` name the shared `ui` views locally; `view_output.h` (the Output pane and its line colouring) is dde's own |
| Panel views | `view_list.h` wraps the shared `ui::list_view`; `view_list_files.h` (the folder browser: rename in place, the right-click menu, dragging rows onto a folder) and `view_list_search.h` are dde's own and hang an `index_item` or a search hit off each row's `data` |
| dd integration | `dd_project.h`/`.cpp` (what a `dd.psd1` offers, the probe that reads it, and the one dd command line), `tool_runner.h`/`.cpp` (one child process at a time, with a queue), `tool_output.h`/`.cpp` (MSVC, clang, CMake, Ninja, CTest and PowerShell diagnostics) |
| C/C++ navigation | `cpp_lex.h`/`.cpp` (tokens), `cpp_index.h`/`.cpp` (declarations and the symbol table) |
| Widgets | `ui.h` (application helpers around the shared `ui` types) |
| Utilities | `util.h`/`util.cpp` (string ops and `windows_host`), `json.h`/`json.cpp` (JSON reader), `calc.h` (expression parser for Calculate Selection), `gitignore.h` (index filtering) |
| Tests | `test.h` (assertions and runner), `test_process.h` (fake processes), `tests.cpp`, `tests_cpp.cpp` (lexer, parser, tool runner and output suites) |
| Build | `CMakeLists.txt` (declares the app with `libdesktop_add_app()` and registers `/test` with CTest), `CMakePresets.json`, `dd.psd1`, `dd.ps1` and `.dd/` (the vendored driver), `pch.h` |

## Adding a command

1. Add one entry to the table in `app_state::make_commands` (`app_commands.cpp`): description, menu text, `command_id`, accelerator, optional enabled and checked predicates, and the lambda. The table is fenced from clang-format, so lay the entry out like its neighbours.
2. Name it in `command_name` (`commands.cpp`) — the `command_id` spelled out, `file_open_folder` — give it a symbol in `command_icon` beside the table, and say why it is dimmed, where that is not plain, in `app_state::disabled_reason`: a sentence, which the drawn menu shows beside a dimmed row as the pointer rests on it.
3. Place it once in `build_menu`, in the group or submenu where a user would look; `should lay the main menu out as Chrome does` holds the menu to one place per command and few enough rows for a small screen. A right-click menu offering Cut, Copy and Paste puts them first.

The entry makes a libdesktop `ui::command`: its `id` is that name, its keys are its `accelerators` and `chord`, and its `update` reads the predicates, bringing its enable and check state, and why it is dimmed, up to date wherever it shows or runs. That command drives the key, through the table's `ui::command_set` (`app_commands::set`) in `app_state::dispatch_key`, and an agent's `command_list` and `command_run`, by its id; a copy of it (`command_menu_item`), found again by the same id, is the main menu's item, a row in the address box's `>` list, and a title-bar button if `create_bars` gives it one; and the entry writes its line of the generated About document. Do not add a parallel dispatch table, and do not also handle the key in a view — `dispatch_key` sees it first, so the view's branch would be dead code.

A second binding goes in `accel_alt`, and a chord's first key in `chord`, as `Ctrl+K` leads Open Folder's `Ctrl+O`; the command set's chords hold the first key until the second comes, and the message bar says so through their hooks. Every binding is unique, a chord's first key is no command's own, and `should keep every binding unique` holds the table to both. A menu text marks its letter with `&` as Windows' and VS Code's do, anywhere in a word — `E&xit`, `Save A&ll` — libdesktop's default rule; a name or a path a menu shows goes through `ui::escape_mnemonic`, or its `&` would mark a letter.

The dd menu's items that come from `dd.psd1` — a target, a test label, a project command — are generated by `build_dd_menu` and take no key. Everything with a key is a table entry.

The shared `ui` views handle Ctrl+A/C/X/V themselves, because an application with no menu behind a view would otherwise have no way to copy. Here the accelerator wins, so the view's branch is unreachable; do not "fix" that by removing the binding.

Global accelerators fire regardless of focus, so a command that acts on "the selection" must decide what the focused pane means — the editor, the file list, the Output pane, or an inline edit box.

## Command-line modes

`/test`, `/spell:<word>`, `/dd[:<folder>]` and `/index[:<folder>]` print to stdout without a window and write no configuration ([docs/design.md](docs/design.md#command-line)). The executable is a GUI program, so PowerShell waits for it, and shows its output, only when the output is piped: `& .\exe\dde-64d.exe /test | Out-String`. On Linux it is an ordinary program, `./exe/dde-64d /test`, and these modes need no display. `-mcp` serves libdesktop's [agent mode](https://github.com/ZacWalk/libdesktop/blob/main/docs/agent.md) on stdin and stdout: a window out of sight, which never appears, on the folder named, writing no configuration either. libdesktop's `tools/mcp_client.py` drives it — input, commands, screenshots — and is how `screenshot.png` is taken, and the one way to look at the window from a session that must not show one; `dde-agent`, a CTest test, drives a session as an agent does.

`/dd` runs the real `dd.psd1` probe through `pwsh`, which unit tests cannot: they have no message loop to deliver its callbacks, and they must never start PowerShell. Run it after changing discovery, the runner or libdesktop's child-process code. In unit tests, give `app_state::spawn` (or `tools::runner::spawn`) a fake, as `test_process.h` does, and answer questions through `app_state::ask_user`.

## dd integration

The platform layer only starts processes and moves bytes: `platform::spawn_child_process` creates the pipes, runs a reader thread per pipe and delivers whole lines on the UI thread. It knows nothing of dd, diagnostics or the Output pane; keep it that way.

`dd_project` is the only place that knows dd's interface. Discovery reads `dd.psd1` as data, with `Import-PowerShellDataFile`; nothing runs the project's `dd.ps1` or `.dd` scripts because a folder was opened. Every dd command is an argument array built by `dd::command_line`, with the repository dd runs in as its working directory — the root folder, or in a workspace the repository chosen in the status bar or holding the document — never an assembled shell string, never an execution-policy override. [docs/design.md](docs/design.md#dd-integration) has the rest, and [Workspaces](docs/design.md#workspaces) how the repository is chosen.

## The vendored dd

`dd.ps1` and `.dd/` are [dd](https://github.com/ZacWalk/dd), unmodified, at the revision whose file hashes [docs/dd-upstream.json](docs/dd-upstream.json) records; never edit them. Project settings live in `dd.psd1`; libdesktop's pin is in `cmake/dd-dependencies.json` (`dependencies.owner = 'application'`). dd's [two modes](https://github.com/ZacWalk/dd/blob/main/docs/mcp.md#two-modes) — CLI, and MCP for an MCP client — and its [commands](https://github.com/ZacWalk/dd/blob/main/docs/cli.md#commands) are documented in its own repository.
