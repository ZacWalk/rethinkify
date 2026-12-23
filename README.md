# Rethinkify

[![Build](https://github.com/ZacWalk/rethinkify/actions/workflows/build.yml/badge.svg)](https://github.com/ZacWalk/rethinkify/actions/workflows/build.yml)

Rethinkify is a native code browser and editor for working across repositories.
It indexes C/C++, Rust, C#, JavaScript/TypeScript and Python without a language server or an on-disk index.

[Website](https://rethinkify.com) · [Published downloads](https://github.com/ZacWalk/rethinkify/releases)

**Navigate** shows the folder tree or code search beside the document. Open a file with `Ctrl+P`, follow a
definition with `F12`, or read rendered Markdown. Switch to **Edit** (`Ctrl+Shift+E`) to work on the source.
Right-click a folder in Files and choose **Open Console Here** to start a shell there without running a script.

**History** (`F4`) puts commits from all workspace repositories on one timeline, newest first. Select a commit
to see the files it changed, then select a file to read its diff. History never writes to Git.

Press `F5` to rescan the workspace, update search and indexes, and check open files against disk. Unsaved edits
stay in the editor. Rethinkify does not watch folders.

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