# Rethinkify

[![Build](https://github.com/ZacWalk/rethinkify/actions/workflows/build.yml/badge.svg)](https://github.com/ZacWalk/rethinkify/actions/workflows/build.yml)

A native reviewer for code an AI agent writes. When the agent writes the code, what is left is reading it:
Rethinkify shows what changed since you last looked, what in it needs your eyes first - a weakened test, a swallowed
error, a function grown complex, code copied rather than reused, a dependency that may not exist - and hands your
notes back to the agent as a prompt. Around the review it is a fast navigator and editor for large repositories and
multi-repo workspaces (**C/C++**, **Rust**, **C#**, **TypeScript/JS**, **Python**), built in C++23 on
[libdesktop](https://github.com/ZacWalk/libdesktop) for Windows, Linux and macOS, with no language server and no disk
cache. Website: [rethinkify.com](https://rethinkify.com).

The Windows installer and Linux amd64 Debian package are available from [GitHub Releases](https://github.com/ZacWalk/rethinkify/releases).

![Rethinkify's Review queue beside a finding opened in the editor, why it needs a look on the rows over its line](screenshot.png)

## The review loop

1. The agent works; Rethinkify follows the disk and reads git, never writing to it.
2. **Review** (`Ctrl+Shift+G`) lists every file changed since the checkpoint: what *needs eyes*, with what was found
   beneath each file, what to *skim*, and what is *reviewed*. A finding opens in the editor with what was found and
   why it matters on a row over its line; `F8` steps through them, and a file's side-by-side changes show the same.
3. `Space` marks a file reviewed and opens the next; `F` in the changes, or `Ctrl+Shift+N`, writes a note on a line.
4. **Copy prompt** puts the notes, and the findings not yet dealt with, on the clipboard for the agent.
5. **Set checkpoint** marks everything reviewed: the agent's next turn is read against what is on disk now.

What the review looks for, and why each signal matters, is in [docs/review.md](docs/review.md).

## Around the review

- **Navigate and Edit** — Rethinkify starts in **Navigate**: the text does not change, Markdown and CSV read as they
  render, and a name that leads somewhere is a link - the status bar says where, a click goes from a use to the
  definition, from a definition to its declaration and back, a right-click offers the rest. **Edit** (`Ctrl+Shift+E`,
  or the status bar) shows and changes the text. **Back** and **Forward** return through every file, finding and
  result the sidebar chose, every jump a link made, and Explore as you left it.
- **Projects** — each project the folder holds (dd, just, make, CMake, Cargo, .NET, Node, Python) is a row above the
  file tree: **Run** opens a console running it, **Console** opens one in its folder; its menu builds and tests.
  Output stays in the console - Windows Terminal or PowerShell on Windows, the system's terminal elsewhere.
- **Explore** (`F4`) — the codebase as a map coloured by Code Health, churn or the review's findings; the change's
  impact and blast radius; `#include`/import graphs and a dependency matrix; complexity × churn hotspots; and
  **Trends**, week by week: complexity added, long and complex functions, duplication, assertions, early churn.
- **Navigation** — `Ctrl+P` quick open (`>` commands, `:` line, `@` symbol, `#` workspace symbol, `%` text), Go to
  Definition, Find References, Go to Test and search over a reverse index built in seconds on 60,000 files.
- **Agents** — an MCP server (`-mcp`) gives an agent the same review: `review`, `change_briefing`, `code_quality`,
  `projects` and the navigation tools ([docs/mcp.md](docs/mcp.md)).
- **Updates and crash reports** — the title-bar lightbulb appears when GitHub has a newer stable release. Click it
  for downloads, or use **Help > Check for Updates** to check again. Rethinkify does not download or install updates
  automatically. The start after a crash sends its report to diffractor.com, never a code file, while
  **Help > Send Crash Reports** is on, as it is unless you turn it off ([docs/deployment.md](docs/deployment.md)).

## Key shortcuts

| Key | Action |
|---|---|
| `Ctrl+Shift+G` | The Review queue |
| `Ctrl+K Ctrl+D` | A file's changes since the checkpoint, side by side |
| `F8` / `Shift+F8` | Next / previous finding |
| `Space` / `F` | In the changes: reviewed and next / a note |
| `Alt+F6` / `Alt+F5` | Next changed file / next change in the file |
| `F4` | Explore |
| `Ctrl+Shift+E` | Navigate / Edit |
| `Alt+Left` / `Alt+Right` | Back / forward |
| `Ctrl+P` / `Ctrl+Shift+P` | Go to file / command palette |
| `F12` / `Shift+F12` | Go to definition / find references |
| `Alt+F` / `F1` | Main menu / About, with every key |

## Building

On Windows, use Visual Studio with the Desktop C++ workload (`dd.ps1` discovers CMake and Ninja).
Install Python 3.9 or later for the agent and MCP checks:

```powershell
.\dd.ps1 build             # Debug and Release
.\dd.ps1 test -L unit      # unit tests, both configurations, no window
.\dd.ps1 test -L headless  # unit tests, agent smoke test, and MCP session test
.\dd.ps1 run               # build Release and launch
```

On Linux and macOS:

```sh
./dd test -L headless
```

The built executables are `exe\rethinkify-64.exe` / `exe\rethinkify-64d.exe` on Windows and `exe/rethinkify-64` /
`exe/rethinkify-64d` on Linux and macOS. To benchmark indexing, reverse-index queries and Explore on any codebase:

```powershell
& .\exe\rethinkify-64.exe /index:C:\path\to\repo 2>&1 | Out-Host
```

## Documentation

- [docs/review.md](docs/review.md) — what the review looks for in a change, and the evidence behind each signal
- [docs/design.md](docs/design.md) — architecture, the review, projects, Explore, workspaces, configuration and
  command-line modes
- [docs/cpp.md](docs/cpp.md) — polyglot C/C++, Rust, C#, TypeScript/JS & Python parsers, where a C/C++ name leads,
  compact in-memory CSR symbol table and compressed reverse index (no disk cache), and real-world codebase benchmarks
- [docs/mcp.md](docs/mcp.md) — MCP server setup, permission tiers, navigation/Explore tools and headless testing
- [docs/deployment.md](docs/deployment.md) — building the Windows installer and Linux Debian package; the update
  check and crash reports
- [AGENTS.md](AGENTS.md) — contributor and coding-agent conventions

## License

[MIT](LICENSE). Links [libdesktop](https://github.com/ZacWalk/libdesktop) under MPL-2.0. Bar icons are a subset of
Microsoft's [Fluent UI System Icons](https://github.com/microsoft/fluentui-system-icons) (MIT).