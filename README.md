# Rethinkify

[![Build](https://github.com/ZacWalk/rethinkify/actions/workflows/build.yml/badge.svg)](https://github.com/ZacWalk/rethinkify/actions/workflows/build.yml)

Rethinkify is a fast, simple code browser for Windows, Linux and macOS. It is for reading code, and for looking
quickly through the changes an AI agent proposes before you commit them.

[Website](https://rethinkify.com) · [Published downloads](https://github.com/ZacWalk/rethinkify/releases)

![Rethinkify showing a changed file beside its committed version](screenshot.png)

## Browse what an agent changed

Open the folder the agent worked in. Every uncommitted change is there to read, with nothing to set up:

- The arrows in the title bar go from change to change, and on to the next file. The count between them shows which
  file you are in, such as **10 of 34**.
- The file tree counts the lines added and removed in each file and folder.
- The **Changes** menu in the status bar shows a file's changes as markers, inline or side by side.

To keep track of what you have read, or send notes back to the agent, use the [review queue](docs/review.md).

## Find your way around

| To go to | Shortcut |
| --- | --- |
| The next or previous change | `Alt+F5` or `Shift+Alt+F5` |
| The next or previous changed file | `Alt+F6` or `Shift+Alt+F6` |
| A file or a workspace symbol | `Ctrl+P` or `Ctrl+T` |
| A symbol in this file or a line number | `Ctrl+Shift+O` or `Ctrl+G` |
| A definition, and back again | `F12`, `Alt+Left` |
| Text across repositories | `Ctrl+Shift+F` |
| Commits across repositories: type to find one | `F4` |

Rethinkify indexes C, C++, Rust, C#, JavaScript, TypeScript and Python in memory, without a language server or an index
on disk. Press `F5` to pick up changes on disk; it doesn't watch folders.

The folder button at the bottom left opens another folder, or a recent one.

Git access is read-only. For a small fix, **Edit** (`Ctrl+Shift+E`) makes the file editable.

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

[Design and command-line modes](docs/design.md) · [Reviewing a change](docs/review.md) · [MCP server](docs/mcp.md) ·
[Packaging](docs/deployment.md) · [Contributor guide](AGENTS.md)

## License

[MPL-2.0](LICENSE), as is [libdesktop](../libdesktop/README.md), which it links. Bar icons are a subset of
Microsoft's [Fluent UI System Icons](https://github.com/microsoft/fluentui-system-icons) (MIT).