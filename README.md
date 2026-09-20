# Rethinkify

[![Build](https://github.com/ZacWalk/rethinkify/actions/workflows/build.yml/badge.svg)](https://github.com/ZacWalk/rethinkify/actions/workflows/build.yml)

Rethinkify is a native code reviewer, navigator and editor for AI-assisted development. It shows what changed
since you last looked, flags what needs attention and turns your review notes into a prompt for the agent.
It indexes C/C++, Rust, C#, JavaScript/TypeScript and Python without a language server or an on-disk index.

[Website](https://rethinkify.com) · [Published downloads](https://github.com/ZacWalk/rethinkify/releases)

![Rethinkify's Review queue beside a side-by-side diff of a C++ change, with Code and Explore in the title bar](screenshot.png)

## The review loop

1. Open **Review** (`Ctrl+Shift+G`) to see changes grouped into **Needs eyes**, **Skim** and **Reviewed**.
   Open a file's side-by-side diff with `Ctrl+K Ctrl+D`.
2. Mark files as reviewed and add notes on specific lines. **Copy as Prompt** combines the notes and remaining
   findings for the agent.
3. **Set Checkpoint** makes the current working tree the baseline for the next review. Without a checkpoint,
   Review compares against Git HEAD. The checkpoint and notes stay in memory and are cleared when you switch
   workspaces. Review never writes to Git.

See [Review signals](docs/review.md) for what gets flagged and why.

## Code and Explore

The title bar switches between **Code** and **Explore**. Files, Search and Review are in the sidebar.

- **Code:** In **Navigate**, follow resolvable C and C++ names and includes as links, read rendered Markdown and
  browse CSV as a table. Switch to **Edit** (`Ctrl+Shift+E`) to change the source. Format C and C++ with
  `clang-format` on `PATH`. Use `Ctrl+P` to open files and `F12` to go to a definition.
- **Explore** (`F4`): See the workspace as a map, inspect change impact and dependencies, and follow code
  hotspots and weekly trends. Back and Forward restore Map folders and dependency graph focus.
- **Projects and agents:** Run, build or test detected projects in an external console. The [MCP server](docs/mcp.md)
  gives agents access to the same workspace navigation, review and Explore tools.

The title-bar lightbulb links to a newer stable release when one is available. Updates are not installed
automatically. See [deployment](docs/deployment.md) for update checks and crash-report settings.

## Building

Rethinkify is written in C17 on [libdesktop](../libdesktop/README.md) for Windows, Linux and macOS. It builds
against the `libdesktop` checkout beside it ([dependencies](../dd/docs/build.md#dependencies)). Use Visual Studio
with the Desktop C++ workload on Windows and Python 3.9 or newer for the agent tests.

```powershell
.\dd.ps1 test -L headless  # Build and run the tests without showing a window
.\dd.ps1 run               # Build Release and launch
```

On Linux and macOS:

```sh
./dd test -L headless
```

Use `asan -L headless` with either wrapper for a sanitizer build.

## Documentation

[Design and command-line modes](docs/design.md) · [Review signals](docs/review.md) · [MCP server](docs/mcp.md) ·
[Packaging](docs/deployment.md) · [Contributor guide](AGENTS.md)

## License

[MIT](LICENSE). Links [libdesktop](../libdesktop/README.md) under MPL-2.0. Bar icons are a subset of
Microsoft's [Fluent UI System Icons](https://github.com/microsoft/fluentui-system-icons) (MIT).