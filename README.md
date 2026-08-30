# dde

[![Build](https://github.com/ZacWalk/dde/actions/workflows/build.yml/badge.svg)](https://github.com/ZacWalk/dde/actions/workflows/build.yml)

The editor for [dd](https://github.com/ZacWalk/dd) projects: open a folder dd builds, edit it, and build, test
and run it from the keyboard, the output streaming beside the code and every error one key away. C++20 on
[libdesktop](https://github.com/ZacWalk/libdesktop), for Windows and Linux, with nothing third-party.

![dde with the apps workspace open, its search panel finding title_bar_parts across the repositories and dde's app_bars.cpp open at a match](screenshot.png)

*dde with a workspace of eighteen repositories open: the search panel finding `title_bar_parts` across them, and
dde's `app_bars.cpp` open at a match.*

## Features

- **Address box** (`Ctrl+P`) — breadcrumbs of where the document is, and VS Code's quick open: a file by fuzzy
  name (`libdesktop readme`, `appst`, `dd_project.cpp:42`), `>` a command, `:` a line, `@` a symbol in the
  document, `#` a C/C++ symbol anywhere, `/` text in the document, `%` text in the files, `?` the prefixes
- **Main menu** (`...`, `Alt+F`) — laid out as Chrome's: opening and saving, rows of Cut, Copy and Paste and of
  zoom, Find in Files and the Command Palette, then File, Edit, View, Go, Git and dd, Help and Exit. Each item
  shows its keys, and a dimmed one says why; each pane's right-click menu starts with Cut, Copy and Paste where
  it offers them
- **Folders and workspaces** — dde works on a folder, opened with `Ctrl+K Ctrl+O`, the status bar, its path in
  the address box or `dde-64 <folder>`, including a folder of repositories side by side; dd runs in the
  repository of the document on screen, or the one chosen in the status bar
- **dd built in** — Build (`F7`), Test (`Ctrl+Shift+T`), Run (`Ctrl+F5`) and Stop on the title bar, and the
  configuration, test label, targets and `dd.psd1`'s own commands in the dd menu. `dd.psd1` is read as data:
  nothing of the project runs because a folder was opened
- **Output pane** (`Ctrl+Shift+U`) — dd's output, live, with its progress in the status bar; `F8` /
  `Shift+F8` or a double-click go to an error's file, line and column
- **git, read only** — each repository's branch, and every file's and folder's lines added and removed beside
  its name; a file's changes against HEAD side by side, unsaved edits and all (`Ctrl+K Ctrl+D`, `Alt+F5`)
- **Folder browser** — create, rename, delete and drag files and folders in place; reveal one or copy its path
- **Search** — live search across the folder, grouped by file (`Ctrl+Shift+F`)
- **Views** — text, Markdown, CSV and hex, chosen by file and remembered; C++, Rust, Python, PowerShell and
  Markdown highlighted in VS Code's Dark+ colours
- **C/C++ navigation** — go to definition (`F12`), switch header and source (`Ctrl+F12`), symbols, and back and
  forward (`Alt+Left`, `Alt+Right`), from a lexical index rather than a compiler
- **Editing** — unlimited undo, word wrap, indenting, spell check on Windows (`Shift+F7`), JSON reformat
  (`Ctrl+R`), sorting lines and evaluating a selected expression (`Ctrl+E`)
- **Nothing lost** — unsaved documents stay in memory, shown red, until saved; dde asks to save only when
  changing folder, exiting or running dd. A file changed on disk is read again, or, under unsaved edits, kept
  with Compare with Disk and Reload from Disk offered. The recent folders and files are remembered

dd needs [PowerShell 7.4](https://github.com/PowerShell/PowerShell) (`pwsh`) on `PATH`, and the git features git;
without them the dd menu says why and stays dimmed, and git's columns do not show.

## Keys

| Key | |
|---|---|
| `Alt+F` | The main menu |
| `Ctrl+P` / `Ctrl+Shift+P` | Go to a file / run a command |
| `Ctrl+O` / `Ctrl+K Ctrl+O` | Open a file / a folder as the workspace |
| `Ctrl+G` | Go to a line |
| `Ctrl+Shift+O` / `Ctrl+T` | Go to a symbol in the document / in the folder |
| `Ctrl+Shift+F` | Search the folder's files |
| `Ctrl+F` / `F3` / `Shift+F3` | Find in the document / next / previous |
| `Ctrl+K Ctrl+D` / `Alt+F5` | A file's changes against HEAD / the next change |
| `F2` | Rename the file or folder |
| `F7` or `Ctrl+Shift+B` / `Ctrl+Shift+T` | dd build / test |
| `Ctrl+F5` / `Shift+F5` | dd run / stop |
| `F8` / `Shift+F8` | Next / previous diagnostic |
| `F12` / `Ctrl+F12` | Go to definition / switch header and source |
| `Alt+Left` / `Alt+Right` | Back / forward |
| `Ctrl++` / `Ctrl+-` | Zoom the editor or the Output pane, whichever has the keyboard |
| `F11` | Full screen |
| `Shift+F7` | Spell check |
| `F1` | About: every command and its key |

## Building

On Windows, Visual Studio with the Desktop C++ workload; the vendored [dd](https://github.com/ZacWalk/dd) finds
it and uses its CMake and Ninja:

```powershell
.\dd.ps1 build                  # both configurations
.\dd.ps1 test --label unit      # the unit tests, both configurations, no window
.\dd.ps1 test --label headless  # the unit tests and an agent's session, no visible window
.\dd.ps1 run                    # build Release, then wait for dde to exit
```

`ctest --preset debug -L headless -V --no-tests=error` (or `release`) reruns the tests without building. The
executable is a GUI program, so pipe it for PowerShell to wait: `& .\exe\dde-64.exe /test 2>&1 | Out-Host`.

On Linux, GCC 13 or later, CMake 3.21, Ninja and the packages
[libdesktop's README](https://github.com/ZacWalk/libdesktop#building-and-testing) lists; dd builds no GUI target
there, so use the presets:

```bash
cmake --preset linux-debug && cmake --build --preset linux-debug   # or linux-release
ctest --preset linux-debug -L headless
./exe/dde-64d                                                      # ./exe/dde-64 for Release
```

The executables are `exe\dde-64.exe` and `dde-64d.exe` (Debug), on Linux `exe/dde-64` and `exe/dde-64d`. A
running copy cannot be rebuilt: close it, or build the other configuration from inside it. libdesktop is pinned
in `cmake\dd-dependencies.json`; a sibling `..\libdesktop` checkout is built in its place.

### Icon

`python tools\generate_icon.py` regenerates `src\res\app.ico`, the teal badge in nine sizes, and
`src\res\app-icon.bmp`, the window's icon on Linux under X11 (Wayland takes it from a desktop launcher, which
dde does not install). `--check` verifies without writing; `--output tmp\icon-128.png --size 128` exports a size.
It needs only Python 3.9 and the vendored `tools\iconlib.py`;
`python -B -m unittest discover -s tools -p test_generate_icon.py` tests it.

### Screenshot

`screenshot.png` is taken through the agent mode dde serves with `-mcp`
([docs/design.md](docs/design.md#command-line)), out of sight and saving nothing, from the folder holding the
repositories, libdesktop among them:

```powershell
python libdesktop\tools\mcp_client.py --exe dde\exe\dde-64.exe --args . `
  --allow write,capture --size 1280x800 --call wait_until_idle `
  --call ui_input '{"steps": "key ctrl+p\ntext ''%title_bar_parts''\nwait 1\nkey enter\nsettle"}' `
  --call wait_until_idle --call ui_input '{"steps": "command view_next_result\ncommand view_next_result"}' `
  --call wait_until_idle --call screenshot path=dde\screenshot.png
```

It searches for `title_bar_parts` and opens the second match; the client compresses the PNG.

## Documentation

- [docs/design.md](docs/design.md) — how dde works: the bars and address box, workspaces and git, panes, dd,
  keys, configuration, the command line and limitations
- [docs/cpp.md](docs/cpp.md) — the lexical C/C++ index behind go-to-definition
- [AGENTS.md](AGENTS.md) — rules for contributors and coding agents

## License

[MIT](LICENSE). The executable includes [libdesktop](https://github.com/ZacWalk/libdesktop), licensed under the
Mozilla Public License 2.0: anyone distributing the executable must tell its recipients where to get libdesktop's
source, with any changes made to it. `tools/iconlib.py` is vendored from libdesktop under the same licence. The
bars' symbols are a subset of Microsoft's
[Fluent UI System Icons](https://github.com/microsoft/fluentui-system-icons), MIT licensed, cut by
`tools/subset_icons.py` into `src/res/icons.ttf`.