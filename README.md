# Rethinkify

[![Build](https://github.com/ZacWalk/rethinkify/actions/workflows/build.yml/badge.svg)](https://github.com/ZacWalk/rethinkify/actions/workflows/build.yml)

Rethinkify is a native code browser for Windows, Linux and macOS. The goal is to make it as fast as possible
to go from a folder of repositories to the line of code you need.

[Website](https://rethinkify.com) · [Published downloads](https://github.com/ZacWalk/rethinkify/releases)

Open a folder and start browsing. Rethinkify indexes C, C++, Rust, C#, JavaScript, TypeScript and Python
in memory, without a language server or an index on disk.

![Rethinkify browsing source code in Navigate](screenshot.png)

| To find | Shortcut |
| --- | --- |
| A file or a workspace symbol | `Ctrl+P` or `Ctrl+T` |
| A symbol in this file or a line number | `Ctrl+Shift+O` or `Ctrl+G` |
| A definition or the place you came from | `F12` or `Alt+Left` |
| Text across repositories | `Ctrl+Shift+F` |
| Commits across repositories | `F4` |

In **Navigate**, click a folder to see its Git changes, then a file to read it. Choose **Markers**, **Inline**
or **Side by side** in the status bar. **Edit** (`Ctrl+Shift+E`) keeps changes in the margin. Git access is read-only.

Press `F5` to pick up changes on disk. Rethinkify keeps unsaved edits and doesn't watch folders. It restores
your workspace and layout on launch. Click the app icon to reopen a recent workspace.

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