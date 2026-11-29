# dde — Design

How dde is put together and why. [README.md](../README.md) says what it does and how to build it, [AGENTS.md](../AGENTS.md) holds the rules for changing it, and [cpp.md](cpp.md) describes the C/C++ index.

## Goals

1. **Fast and small.** No dependency beyond libdesktop and the standard library. A file loads once into one immutable buffer, and its lines are slices of it until edited.
2. **One obvious mental model.** The left pane lists things to open; the middle pane shows the current document; the Output pane, when it is showing, holds what dd printed last. Everything else is a mode of one of those.
3. **Nothing hidden.** No background writes, no autosave, no telemetry, and none of the project's own scripts runs because a folder was opened. What dde starts by itself only reads: `pwsh`, to read `dd.psd1` as data, and git, for each repository's branch and count of changes ([Git](#git)). Configuration is written at shutdown.
4. **dd is the build.** dde knows nothing of CMake or the compiler. It runs the project's dd, shows what dd prints, and turns the diagnostics in it into places to go.

## Layers

```
libdesktop (separate repo)      core, platform, render and ui: values, OS services, drawing, controls and views,
                                and the address box's parts: the box with completions, breadcrumbs, fuzzy matching
        ↑
app.cpp / app_state.h           Application: document index, search, commands, session, dd
app_bars.cpp                    The title bar, the status bar, the address box and the one key dispatcher
quick_open.*                    What the address box finds: files, commands, lines and symbols
workspace.*                     The repositories in the folder, and git's status of each
        ↑
view_*.h                        Panes: document views, list panels and the Output pane
document.* / document_syntax.*  Text model: a libdesktop text buffer with a path, an encoding and a highlighter
dd_project.* / tool_*.*         dd: what dd.psd1 offers, the runner, diagnostics
cpp_lex.* / cpp_index.*         C/C++ index
json.* / util.* / calc.h        Leaf utilities
```

[libdesktop](https://github.com/ZacWalk/libdesktop) declares four layers in `libdesktop/core.h`, `platform.h`, `render.h` and `ui.h` (`core::`, `platform::`, `render::`, `ui::`); dde links `libdesktop::ui`. `app_state` is both the `ui::app` and the `ui::frame_host` of the one window `ui::create_app_frame` makes, and owns its title bar, status bar, split elements and view controls. The text buffer, the syntax highlighters and the document, Markdown, CSV, hex and list views are libdesktop-ui's ([docs/ui.md](https://github.com/ZacWalk/libdesktop/blob/main/docs/ui.md)): each `view_*.h` names one locally, and dde adds only application policy — the message bar, Escape, zoom and the popup menu — through `ui::view_context` (`app_views.cpp`). Native input and window events arrive through platform callbacks.

### Threading

Documents, the folder index and the views belong to the UI thread. Loading a file, indexing the folder, searching, matching what the address box is asked and rebuilding the C/C++ index run on libdesktop's background workers, each on a snapshot taken on the UI thread, and hand their result back to the UI thread, through the `platform::executor` `app_state` is made with: `executor::process()`, which is `platform::run_async` and `platform::run_ui`. A worker never dereferences a live `index_item` or `document`, and a generation number discards a result that a newer request has overtaken.

A running dd command adds one reader thread per pipe inside libdesktop's `platform::spawn_child_process`, as does each `git status`. They own nothing but a byte buffer: each splits its stream into lines and hands every complete line to the UI thread through `platform::run_ui`, behind a shared cancelled flag, so no callback arrives after the process object is gone.

Opening a document is asynchronous, so anything that depends on the loaded text, such as selecting a search match, is passed to `load_doc` as a completion callback. Most tests make `app_state` with `executor::immediate()`, which runs each piece of work at once; tests of that ordering make it with a `deferred_executor`, which holds the work and runs it on `pump()` as the message loop would.

### Invalidation

Views never repaint directly. They set bits in an atomic mask (`invalid::` in `app.h`), and `platform::app::idle()` applies the layout, scrollbar, caret, list population and repaint they ask for once per pump. Search debounce is separate: `on_search` sets a due time and a short `platform::set_frame_delay`, and `frame_tick()` starts the search when the due time arrives.

A document reports three kinds of change to its host, and the difference is what keeps typing cheap:

- `invalidate_lines(start, end)` — **repaint only**, for selection and caret movement. No layout, no highlighting.
- `lines_changed(start, end)` — **the text changed**: those lines are re-wrapped and re-highlighted.
- `line_count_changed(at, delta)` — **lines were inserted or erased**: the view splices its per-line arrays (wrap offsets, row positions, highlight cookies) by `delta` instead of rebuilding them, so pressing Enter costs the same in a 50,000-line file as in a 5-line one.

## Window layout

```
┌──────────────────────────────────────────────────────────────────────────────────────────┐
│ ◆ dde  ‹ ›       apps › dde › src › app.cpp       Build Test Run Stop │ Output   … – □ × │  title bar
├────────────────┬─┬──────────────────────────────────┬─┬──────────────────────────────────┤
│ folder browser │ │ document pane                    │ │ Output pane                      │
│ OR search      │▓│ text / markdown / csv / hex      │▓│ > dd build debug                 │
│        +12 −3  │ │ OR a file's changes against HEAD │ │ ...                              │
│                │ │                                  │ │ > exit code 0                    │
├────────────────┴─┴──────────────────────────────────┴─┴──────────────────────────────────┤
│ ▢ apps  ⑂ dde  main · 3 changed    dd build debug  12/345 ━━━━━━────               Debug │  status bar
└──────────────────────────────────────────────────────────────────────────────────────────┘
```

The window draws its own caption (`ui::frame_style::drawn_caption`), and its two bars are libdesktop's (`ui/app_bars.h`), laid out as Diffractor, Potato and ImageWalker 3.0 lay out theirs (`app_bars.cpp`). There is no menu bar. The window's title names the document and the folder it is worked on in, `app.cpp - apps - dde`, as VS Code's does.

The text editor and Markdown preview reserve a wide scrollbar for a minimap, as VS Code's: it takes the share of the pane that shows as many columns as the text beside it — at 100% scale never under 48 pixels, at most 104. A visible character is one physical pixel in its syntax colour, muted towards the background (`ui::view_theme::map_color`); spaces, tab indentation and empty lines are blank. The map follows word wrap, samples rows when the document is taller than the track and clips long rows. The thumb shows the visible part, a blue line marks the caret row even offscreen, and a click or drag on the map scrolls without moving the caret. The window paints to the edge; grab its outermost part to resize, or the inside of the scrollbar to scroll.

- **The title bar** (`ui::title_bar`) holds the logo and name; Back and Forward, the navigation history (`Alt+Left`, `Alt+Right`); and the centred address box. Build, Test, Run, Stop, Output and the main menu (`…`) sit together beside the address, separate from the window's own buttons. `Alt+F` opens the menu under its button (`ui::toolbar::open_menu`). In a narrow window Back stands alone on the left and dd's buttons give way to the main menu's dd ▸. Dragging the bar moves the window.
- **The main menu** is built from the command table by `build_menu` ([The main menu](#the-main-menu)).
- **The status bar** (`ui::status_bar`) starts with the folder dde works in, its name beside a folder: a press offers Open Folder..., the folders opened before, and the folder open itself — revealed in the system's file browser, its path copied, refreshed ([Opening a folder](#opening-a-folder)). Then the repository dd runs in, with its branch and how many files have changed; a press lists every repository to choose from ([Workspaces](#workspaces)). In the middle is what dd is doing — the command, then Ninja's `12/345` and a bar showing how far it has got, sliding while that is unknown — and afterwards its summary. On the right is the configuration Build and Clean use.

A button's tooltip is its command's description and keys (`ui::command_tooltips`); a dimmed button says why it is dimmed, as the menu does. The buttons read their enabled and checked state from the command table once per idle pass (`refresh_bar_states`), and are brought up to date only as it changes; after a command runs, from wherever it was run, the bars are brought up to date at once (`ui::on_command_run`). Their symbols, and the menus', come from `src/res/icons.ttf`, a 13 KB subset of the Fluent UI System Icons font (MIT, from [Microsoft](https://github.com/microsoft/fluentui-system-icons)) that ImageWalker 3.0 embeds, cut by `tools/subset_icons.py` (`python tools\subset_icons.py --check` verifies it) and named in `src/icons.h`.

### The main menu

`…` drops down VS Code's commands in Chrome's order, short enough for a small screen and each command in one place:

| Group | Holds |
|---|---|
| Files | New File (`Ctrl+N`), Open File... (`Ctrl+O`), Open Folder... (`Ctrl+K Ctrl+O`), Open Recent ▸ — the folders opened before, the files opened most recently and More..., which lists the folders in the address box |
| Saving | Save (`Ctrl+S`), Save As..., Save All (`Ctrl+Shift+S`) |
| Edit row | Cut, Copy and Paste, one row of buttons (`ui::command::buttons`), as Chrome's Edit row |
| Zoom row | Zoom Out, the editor's text size as a percentage of its usual — chosen, it puts the text back to that — Zoom In, and Full Screen (`F11`), which the window leaves before its place is saved |
| Finding and menus | Find in Files (`Ctrl+Shift+F`), Command Palette... (`Ctrl+Shift+P`), then submenus named as an IDE's menus are: |
| File ▸ | Rename... (`F2`), New Folder; Reveal in File Explorer (`Shift+Alt+R`; Open Containing Folder on Linux), Copy Path (`Shift+Alt+C`), Copy Relative Path (`Ctrl+Shift+Alt+C`); Compare with Disk, Reload from Disk; Refresh |
| Edit ▸ | Undo, Redo; Find... (`Ctrl+F`), Find Next and Previous (`F3`, `Shift+F3`); Delete, Select All; Reformat JSON, Sort & Remove Duplicates, Calculate Selection, Spell Check |
| View ▸ | Output (`Ctrl+Shift+U`), Word Wrap (`Alt+Z`), Markdown Preview (`Ctrl+M`), each checked while on |
| Go ▸ | Back, Forward; Go to File (`Ctrl+P`), Symbol in File, Symbol in Workspace and Line; Go to Definition, Switch Header/Source; Next and Previous Diagnostic |
| Git ▸ | Show Changes (`Ctrl+K Ctrl+D`), Next and Previous Change (`Alt+F5`, `Shift+Alt+F5`); Refresh Git Status ([Git](#git)) |
| dd ▸ | The whole dd menu, Build, Test, Run and Stop first ([The menu and its keys](#the-menu-and-its-keys)) |
| Help ▸, Exit | About dde (`F1`) and Run Tests |

A file command acts on what the keyboard is in: the folder browser's one selected row while it has the keyboard, else the document (`app_state::target_item`). Every item has its symbol (`command_icon` in `app_commands.cpp`) and its first keys, a chord as its two keys; About lists every binding. A dimmed item — Stop, *Nothing is running*; Go to Definition from the folder browser, *Only in the text editor* — says why in a bubble as the pointer rests on it: the command's `disabled_reason`, from `app_state::disabled_reason`, brought up to date by its `update` as the menu opens; dd's own submenu says it once, on its first line. A row's buttons show only their names; their keys and why they are dimmed are in their tooltips. Labels mark their letters as Windows' and VS Code's do, anywhere in a word — `E&xit`, `Save A&ll`; a path or a name a menu shows is passed through `ui::escape_mnemonic`. Submenus are made as they open, so they show what holds then. There is no Settings item, as dde has no settings to show (`dde.ini` is written as it exits, [Configuration](#configuration)), and no Replace: Find selects each match, which the editor then changes.

Each pane's right-click menu holds what a user reaches for there, each item the table's command with its keys, and Cut, Copy and Paste first where it offers them:

| Pane | Its menu |
|---|---|
| Editor | Cut, Copy and Paste, a row of buttons; Compare with Disk and Reload from Disk when the file changed on disk under unsaved edits; spelling suggestions and Add to Dictionary on a misspelling; Undo, Redo; Delete, Select All, Find...; Go to Definition and Switch Header/Source in a C or C++ source; for a saved file Show Changes in a repository, Copy Path, Copy Relative Path and Reveal |
| Folder browser | New File, New Folder; Show Changes, Reveal, Copy Path — Copy Paths inside a Shift-selected run — Copy Relative Path; Rename..., Delete; Collapse Folders, Refresh, Open Folder... |
| Search panel | on a result Copy Location, then Open Result and Reveal; on a file's header Copy Path, then Expand or Collapse and Reveal; Next and Previous Result; Collapse All, Expand All, Refresh Search, Close Search |
| Output | Copy, Select All; Next and Previous Diagnostic; Stop, Clear Output, Hide Output |
| Changes | Open in the Editor, Next and Previous Change, Close Changes |

The Output pane opens when a dd command starts and is toggled with `Ctrl+Shift+U`. The divider beside the browser is the browser's scrollbar too, as Diffractor's beside its lists: one column, whose upper half drags the divider and whose lower half is the list's track, with a blue mark where each selected row is; while nothing scrolls the whole column drags the divider, and the wheel over it scrolls the list (`ui::split_element::bar_scrolls_first`). Drag the divider between the editor and Output to redistribute their space. The second divider stays to the right of the first, and dragging either leaves keyboard focus where it was.

`view_mode` is the cross product of `view_content` (`edit_text`, `markdown`, `csv`, `hex`) and search panel on or off. `app_state::set_mode` swaps the document pane's control for the matching view and points the left pane at the file list or the search panel; `place_panes` puts the changes in the document pane's place while they show ([Git](#git)).

## The address box

While nobody is typing in it, the address box shows where the document on screen is, as breadcrumbs: the folder dde has open, then each folder down to the file — in a workspace the repository is the second part. A press on a folder's part lists what that folder holds, folders first: typing filters the list, `Enter` on a folder goes into it and `..` climbs out, and a file opens. A press on the document's own part lists its symbols (`@`). When the bar is too narrow, the key that opens the box, shown at the end, goes first, and then the parts nearest the root give way behind `…`, which lists them. A press beside the parts, or `Ctrl+P`, opens the box for typing.

Typing, it is a quick open in the manner of VS Code's: a list of results drops down under it, and a prefix chooses what it finds.

| Prefix | Finds | Key |
|---|---|---|
| none | Files by name. Empty, the files opened most recently, then the folders opened before and Open Folder.... `name:line` and `name:line:column` open at that place; a whole path opens as it is, a folder's as the workspace | `Ctrl+P` |
| `>` | Every command the main menu offers now, with its key, titled by its menus — `dd: Run Target: dde`, `Git: Show Changes`, but `Go to Line...` rather than `Go: Go to Line...` — so dd's verbs, the targets and the project's own `dd.psd1` commands for dd's repository are all here; a row's buttons are commands each, named by the table. Those run most recently come first | `Ctrl+Shift+P` |
| `:` | A line of the document, `:line` or `:line:column` | `Ctrl+G` |
| `@` | The document's own symbols: its C and C++ declarations from the index, or a Markdown document's headings, in order | `Ctrl+Shift+O` |
| `#` | C and C++ declarations across the folder | `Ctrl+T` |
| `/` | Text in the document: a row for each match, showing its line, in the order of the document, with the first after the caret chosen. Case counts only where the text has a capital in it. Chosen, the match is selected, and `F3` and `Shift+F3` then step through the rest, wrapping, the message bar saying which it is: `Match 3 of 12 for 'name'` | `Ctrl+F` |
| `%` | Text in files: runs the search panel's search for what was typed | |
| `?` | The prefixes, each of which, chosen, goes into the box | |

Open Recent ▸ More... asks the box for the folders opened before, with Open Folder... after them, and dd ▸ Choose Repository... for the repositories.

Files are ranked as VS Code ranks them (`core::fuzzy`): every character of a term must appear in order, and a match scores more at the start of a word, on a camelCase hump, after a path separator or a `_`, `-` or `.`, and for running on from the one before. A match in the file's name outranks one that needs its folder, and one at the name's start outranks both. A query of several words needs all of them, so `libdesktop readme` finds `libdesktop\README.md` among a workspace's eighteen. A word that starts a repository's name lifts that repository's `README.md` and `AGENTS.md` to the top: `dde` offers `dde\AGENTS.md` first. Files opened recently that match lead, under their own heading, followed by up to 60 others, and, in a workspace, any repository whose name a word starts, to choose for dd.

The keys are Diffractor's address box's (`ui::completion_session`). `Up` and `Down` preview a result in the box without changing what was typed, `Page Up` and `Page Down` move a page, `Tab` accepts the result into the box and asks again, `Enter` chooses the selected result — or, with none, opens what the box says as a path — and `Escape` returns to what was typed, then closes the box. Leaving the box puts back what was typed over a preview. A click on a result chooses it. Keys the box has no use for — function keys, and `Ctrl` and `Alt` combinations other than an edit's own — still reach the command table, so `F7` builds while the box is open.

Each keystroke asks the provider its prefix chooses (`quick_open.cpp`), which takes a snapshot on the UI thread — the folder's file catalog, a flat list of relative paths rebuilt only when the folder index changes, and the recent files — and returns a job that matches it on a worker. A generation number drops an answer a newer keystroke has overtaken, and a job that finds itself overtaken stops early. The list keeps the last answer, marked busy, until the next arrives, so typing never waits; on `C:\code\apps` an answer takes about a millisecond for files and five or six for `#` ([Workspaces](#indexing)). `#` reads a catalog of every declaration, copied from the C/C++ index on the worker that builds it; `@` asks the live index, brought up to date with the open documents.

### The shared autocomplete

The address box is libdesktop's box with completions ([ui.md](https://github.com/ZacWalk/libdesktop/blob/main/docs/ui.md#boxes-with-completions)), which other applications use too: `ui::completion_box` — the edit, the results' popup and the editing session, with the keys above — over a `ui::completion_router`, `ui::breadcrumbs` while nobody types in it, and `core::fuzzy` ranking the files. What is dde's is what the box finds and what choosing does: a provider for each prefix in `quick_open.cpp`, registered with the router, whose jobs read only their snapshot and whose items carry their own actions; and in `app_bars.cpp`, the box swapped with the breadcrumbs as it opens and closes, a crumb's pick, and the address given back to the view the keyboard came from. A change to how the box behaves belongs in libdesktop, with its test there.

## Documents

A `document` is libdesktop-ui's `text_buffer` plus what makes it a file: a path, an encoding, line endings, loading and saving (`document.h`).

- **Loading** reads at most 2 MB. A larger file keeps its first 2 MB, cut at a character boundary, and opens read-only; a truncated document refuses to save, so the rest of the file cannot be lost. A file with a binary extension or binary content opens in the hex view. UTF-16 is decoded to UTF-8 once, on load.
- **Lines** are UTF-8 and slices of the loaded bytes until edited, when they own their text. All coordinates (`text_location.x`) are **UTF-8 byte offsets**, not columns or codepoints; display columns come from a per-line cache that expands tabs.
- **Undo** is a linear list of grouped insert and erase steps with a redo cursor. `undo_group` is an RAII scope that commits on destruction, and undoing back to the last save marks the document clean.
- **Saving** writes a temporary file and replaces the original with it. The encoding found on load goes back out: UTF-16 stays UTF-16 in its byte order, a byte-order mark is kept or left out as it was, and line endings are preserved; a document with none of its own, such as a new one, takes the system's — CRLF on Windows, LF on Linux. Before overwriting, a save checks the file's timestamp and asks if it changed on disk ([Changes on disk](#changes-on-disk)).
- **Residency.** Documents live in the folder index. Switching files never prompts; unsaved documents stay in memory with their undo history and show red in the folder browser. dde asks to save only when the root folder changes, on exit and before a dd command. Unmodified documents past the 24 most recently opened are dropped and reloaded on demand; modified, read-only and generated documents never are.

Highlighters are libdesktop-ui's (`ui/syntax.h`): per line, carrying a 32-bit cookie from the line before, so an edit re-highlights from where it happened rather than from the top. Their colours are VS Code's Dark+ theme's: control flow apart from other keywords, types, functions, constants, escapes and the names around them each in their own ([ui.md](https://github.com/ZacWalk/libdesktop/blob/main/docs/ui.md)). `document_syntax.cpp` is dde's choice of highlighter: by extension for text — C++, Rust, Python and PowerShell — Markdown's for Markdown, and the plain one for CSV and hex, which draw their own text.

### Changes on disk

dde watches the folder it has open, and everything in it, through libdesktop's `platform::monitor_folders` (`app_disk.cpp`). The watcher names the folder each change happened in. One the folder browser leaves out — ignored by a `.gitignore`, or a workspace's folder not yet opened — is passed over; the rest are gathered until 300 ms pass without another, so a build, a checkout or a save made of several writes is acted on once.

- **Open documents.** Each document read from a file is compared with the file's timestamp. One without unsaved edits is read again where it was: the caret and the selection stay, on lines the file still has, the view keeps its scroll, and the message bar says it was read again. Undo starts over, as its steps were taken in the text replaced. One with unsaved edits keeps them, and the message bar says the file changed, once for each change and again whenever the document is chosen; nothing asks in the way. The editor's right-click menu then offers, after Cut, Copy and Paste, Compare with Disk, which shows the document beside its file as it is on disk in the changes' place ([Git](#git)), and Reload from Disk, which asks before taking the disk's; both are in the main menu's File ▸ too. Saving over a file that changed still asks first.
- **Files gone.** A document whose file went is let go where nothing of it would be lost — no unsaved edits, and not on screen. Otherwise it is kept, marked `D` in the folder browser and `(deleted)` in the title, until Save writes it back.
- **The tree.** Each changed folder is listed again off the UI thread, under the `.gitignore` rules the index applies there, and what came and went is put in place: a new folder arrives indexed with everything in it, a file gone leaves the browser, and the address box and the search shown follow. Some changes are past patching, and have the whole folder indexed again as `F5` does: a `.gitignore` changed, whose rules reach below its folder; a folder come or gone at the top of a folder that is not one repository, as it may be a repository; and a file or folder gone with a document still open in it. Reading the whole folder again keeps a workspace's folders that were opened listed, and each document open in them as it was.
- **git, dd and C/C++.** A change in a repository's files, or in its `.git` — a commit, a checkout or a stash made elsewhere — asks git for the repository's status again. A change beside the `dd.psd1` dd reads has it read again if its timestamp moved. A C/C++ source changed, added or removed outside dde has the C/C++ index built again, off the UI thread; a save from dde needs no rebuild, since the index reads an open document as it is.
- **Coming back.** The window coming to the front compares the open documents with their files as well, for what the watcher cannot see: a file outside the folder open, or a network share.

## Views

```
view_base                       scroll offset and content extent
├── text_view                   fonts, message bar, clipboard, zoom, Escape
│   └── doc_view                document, caret, selection, word wrap, hit-testing, painting
│       ├── edit_doc_view       writable: the document pane
│       └── read_only_doc_view  no caret, no horizontal scroll, word wrap fixed, keys scroll
│           ├── markdown_doc_view
│           ├── csv_doc_view
│           ├── hex_doc_view
│           └── output_view     the dd Output pane
├── list_view                   rows, selection, hover, keyboard navigation
│   ├── file_list_view          folder tree, inline rename, drag and drop
│   └── search_list_view        search box, grouped results
└── diff_view                   a file's changes against HEAD, side by side
```

Everything but `output_view`, `diff_view` and the two list panels is libdesktop-ui's, named by a one-line header. A list row is a `ui::list_item`; the panels hang their own object off its `data` — an `index_item` in the folder browser, a search hit in the search panel — and the shared list never looks inside it.

The split between `edit_doc_view` and `read_only_doc_view` keeps the read-only panes predictable: no caret, no horizontal scrolling, no word-wrap toggle, and arrow keys that scroll rather than move an invisible cursor.

## Panes

| Pane | Purpose | Opens with | Leaves with |
|---|---|---|---|
| **Folder browser** | Navigate the root folder; create, rename, move and delete files and folders | default | — |
| **Search** | Live text search across the root folder | `Ctrl+Shift+F` | `Escape` |
| **Text editor** | The only place text can be changed | default | — |
| **Changes** | A file's changes against HEAD, side by side ([Git](#git)) | `Ctrl+K Ctrl+D`, Show Changes | `Escape`, `Ctrl+K Ctrl+D`, a double-click opening the editor at the line |
| **Markdown preview** | Read rendered Markdown | automatic for `.md` and `.markdown`; `Ctrl+M` on any text | `Escape` |
| **CSV table** | Read `.csv` as an aligned table | automatic for `.csv` | `Escape` |
| **Hex** | Read binary files | automatic for binary content | — |
| **Output** | What the last dd command printed, live | a dd command, `Ctrl+Shift+U` | `Escape` returns the keyboard to the editor |

Each document remembers its own content view, so switching away and back restores what you were looking at.

### Folder browser

Click or arrow-key to preview a file, with focus staying in the list; `Enter` opens it and moves focus to the editor. Clicking a folder expands or collapses it. A press only selects: a row opens — a file, or a folder opened or closed — as it is let go where it was pressed, so a press that moves a few pixels drags instead. Dragging rows onto a folder, or onto a file in one, moves them there, on disk and in the tree, a document open in them going with them, unsaved work and all; the folder they would go to is outlined as they pass over it, the list scrolls near its ends, and `Escape` drops the drag. Nothing moves into itself or below itself, nor over a name the folder holds already, which the message bar says (`app_state::move_items`). The folder they went to opens to show them.

Its right-click menu is in [The main menu](#the-main-menu)'s table. Rename and Delete take folders too: a folder renamed takes the documents open in it along, and a folder deleted goes to the wastebasket with everything in it, after a question that counts its unsaved documents. A new folder is named in place as soon as the index holds it, and a document never saved is renamed in memory, to be saved under its new name. Delete sends to the Recycle Bin, or on Linux the Trash, after asking. A file the wastebasket cannot take — a network share, or on Linux a file on a Windows drive under WSL or a memory file system — is never destroyed without its own question, which says the file will be deleted for good; a file that was to go to the wastebasket and cannot, held open by another program, is left where it is. A right-click inside a Shift-selected run keeps the run, so Copy Paths takes every row in it; Rename and Delete act on one file, so a run offers neither. New items are named `new-file.md` and `new-folder`, suffixed `-2`, `-3`, … until unique. Names are refused when they hold a path separator or another character Windows forbids, are `.` or `..`, end in a dot or a space, or name a reserved device — on Linux too, so the project still checks out on Windows. Files dropped on the panel from another program are copied in.

What git says of a row is in columns at its end, apart from its name ([Git](#git)): a repository's branch, its lines added in green and removed in red, and how many files changed; a folder's totals; a file's lines, and a letter for a change the lines cannot say — `U` untracked, `A` added, `R` renamed, `!` conflicted. A folder holding only files new to git is marked `•`, and a document kept open after its file went from the disk `D` ([Changes on disk](#changes-on-disk)). The columns line up down the list, and a narrow panel gives up the ones furthest from the row's end first (`ui::list_item::trailing`).

### Folder index

Indexing is recursive and runs off the UI thread. `.git` is always skipped, and every `.gitignore` met on the way down applies to the subtree below it, so build output stays out of the browser, out of search and out of memory. The matcher (`gitignore.h`) covers the subset `.gitignore` files use; it does not match character classes, so a pattern with one hides nothing rather than hiding the wrong files. A workspace's folders that are not repositories are the exception: they are listed a level at a time as they are opened ([Workspaces](#indexing)).

### Search

Typing runs a live search 150 ms after the last keystroke, and a newer query cancels the one in flight. A longer query can only match where a shorter one did, so a query that extends the previous one rescans only the files that matched it; any edit or reindex disables that narrowing until the next full scan.

Results are grouped under a collapsible header per file, with the relative path and match count. Selecting a match opens the file and selects the match once the file has loaded; focus stays in the panel until `Enter`. Search stops at **5,000 results** (the count then reads "limit reached"), skips files over **10 MB** and binary files, and keeps at most **400 bytes** of context around each match, so a minified file with megabyte-long lines costs neither memory nor paint time.

### Text editor

Unlimited per-document undo. Word wrap (`Alt+Z`) is application state, applied to every editable view and remembered. `Tab` and `Shift+Tab` indent and unindent; `Ctrl+R` (Reformat JSON) puts each member and element on a line of its own, tab-indented, keeping comments and trailing commas, and leaves a document that is not JSON alone; Edit ▸ Sort & Remove Duplicates sorts the lines byte-wise and drops repeats; `Ctrl+E` replaces a selected arithmetic expression with its value; `Ctrl+F` finds text in the document ([The address box](#the-address-box)). Double-click or `Ctrl+click` selects a word, the left margin selects lines, and `Ctrl+click` in the margin selects everything. Dragging a selection moves it, or copies it with `Ctrl` held; `Escape` cancels the drag. The caret's row carries a highlight band while the editor has focus. A jump — a match found, a definition, a diagnostic, a search result — lands in the middle of the view unless it is in sight already (`ui::doc_view::reveal`).

### Markdown, CSV and hex

The **Markdown** preview is `ui::markdown_view`. It draws the source, markers and all, laid out from `ui::md`'s parse — headings, emphasis, code, links, lists and tables — so selection works as in the editor and what is selected is what is in the file. dde does not follow links.

The **CSV** table is `ui::csv_view`: RFC 4180 quoting, aligned columns under a header row, width-capped columns with wrapped cells and numbers right-aligned. Copying gives the records as they are in the file.

The **hex** view shows an 8-digit offset, 16 bytes and their ASCII on each row.

## Workspaces

A folder is a **repository** when it holds `.git` or `dd.ps1`. A folder that is not one, but has repositories among its own folders — `C:\code\apps`, whose eighteen folders are each a repository — is a **workspace** (`workspace.cpp`). A folder that is itself a repository is that one repository, and everything below works as it would for one.

### Opening a folder

dde opens the folder it had open last, or the current directory the first time, or the folder named on its command line, `dde-64 C:\code\apps`. Open Folder... (`Ctrl+K Ctrl+O`, VS Code's chord) asks the system's folder picker — libdesktop's drawn one on Linux — for another, starting at the folder open now; the status bar's folder button, the main menu, the folder browser's right-click menu, the `>` list and the address box with nothing typed in it offer it, and with nothing open the message bar names its keys. A folder's whole path typed into the address box opens it too, and so do Open Recent and the folders opened before that the status bar's folder button lists. Each makes the folder the workspace as starting dde on it does (`app_state::open_folder`): it asks to save what is unsaved, indexes the folder, finds its repositories and their git status, reads dd's manifest, puts the folder first among those opened before and reopens the document last open in it. A picker answered as cancelled, as an agent session answers one, changes nothing.

### Indexing

In a workspace each repository is indexed in full under its own `.gitignore` files, as are the files at the workspace's top level. Its other folders — `tmp\`, scratch space and build trees, or `.vscode\` — have no `.gitignore` above them and can hold more than every repository together, so they are listed a level at a time as they are opened in the folder browser, or as a document inside one is opened, and nothing below is read until then. What has been listed is found by the address box and by search like everything else. In the folder browser a repository's row carries its branch, its lines added and removed and how many files have changed, in columns at its end: `dde   main  +120  −45  3`.

Measured with `dde-64.exe /index:C:\code\apps`, Release:

| | |
|---|---|
| Repositories | 18; `.flatpak-builder`, `.vscode` and `tmp` listed when opened. `tmp` holds 35,053 files, 959 of them outside what the `.gitignore` files inside it exclude |
| Folder index | 3,610 files in 630 folders, 145 ms |
| Address box catalog | 354 KB, built in 1.7 ms |
| Working set | 12 MB before indexing, 14 MB after |
| A keystroke, files | 0.3–1.1 ms median and at most 2.1 ms, for `a`, `app.cpp`, `readme`, `libdesktop readme`, `dde`, `appst`, `ui/app`, `cmakelists` and `dd_project.cpp:42` |
| C/C++ index | 122,094 declarations from 1,969 sources, parsed in 1.5 s on a worker; the `#` catalog 7.1 MB, built in 39 ms |
| Working set with both | 48 MB |
| A keystroke, `#` | 5–6 ms median and at most 7.5 ms, for `app_state`, `make_edit`, `title_bar` and `complet` |

### dd's repository

dd runs in one repository at a time. It is the one chosen in the status bar; failing that, a folder's only repository; failing that, the repository the document on screen is in, followed as documents change. A document outside every repository, such as the workspace's own `AGENTS.md`, leaves dd where it was. The status bar's repository button lists every repository with its branch and changes, with Follow the Document to go back to following; dd ▸ Choose Repository... and a repository among the address box's results choose too.

Discovery is per repository: `dd.psd1` is read, as data, from the repository dd is about to run in, and what it said is kept for each repository until the file's timestamp moves, so moving between repositories reads each once. A `dd.ps1` without dd's `.dd` folder beside it — a project's own script of that name — is not dd: the dd menu says `dd.ps1 in <repository> is its own script, not dd`, reads nothing and runs nothing. A repository with dd and no `dd.psd1`, such as dd's own, offers dd's verbs. The Output pane belongs to the folder, not the repository: changing repository keeps it.

### Git

dde only reads git, with three commands, each an argument array through `platform::spawn_child_process` with the repository as its working directory, and each after the same prefix:

```text
git --no-optional-locks -c core.fsmonitor=false -c core.quotePath=false ...
    status --porcelain=v2 --branch                                         what changed
    diff HEAD --numstat --no-renames --no-ext-diff --no-textconv --no-color   how many lines
    cat-file -p HEAD:<path>                                                a file's text in HEAD
```

`--no-optional-locks` keeps git from refreshing the index, the one write a read would otherwise make; `core.fsmonitor=false` keeps it from starting a file-system monitor or running a hook the repository's configuration names; `core.quotePath=false` has it write a path as it is, UTF-8, rather than octal escapes. `--no-ext-diff` and `--no-textconv` keep the repository's own diff drivers from running.

**Status.** For each repository with a `.git`, `git::status_runner` runs `status`, then `diff --numstat`, at most three repositories at once; a repository asked about while it runs is asked again once it finishes. `git::status_parser` reads the lines as they arrive: the branch from `# branch.head`, and each entry — modified, added, deleted, renamed, copied, a type change, conflicted or untracked — with its path, a rename's new one; porcelain quotes an unusual path, so each entry stays one line, and `git::unquote_path` reads it back. `git::numstat_parser` adds each file's lines added and removed, and `status::finish` sums them into every folder above it. A `numstat` that fails — a repository with no commit yet has no HEAD — still delivers the status, without counts. The folder browser shows what they found in columns ([Folder browser](#folder-browser)), and the status bar the repository's branch and how many files changed.

A repository on a Windows drive as WSL mounts it, `/mnt/c/...`, is a checkout Git for Windows made, with the CRLF working files its default `core.autocrlf=true` gave them. WSL's git, with its own configuration, would count each as changed against its LF blob, so there dde adds `-c core.autocrlf=true`; git does not convert a file whose blob already holds CRLF, so this only removes line-ending differences, and the counts match Git for Windows'.

Status is asked for after the folder is indexed — on opening it, and on `F5` — for a document's repository after saving, renaming, moving or deleting in it, for the repository a dd command ran in when it finishes, when the folder watcher sees a change in the repository or its `.git` ([Changes on disk](#changes-on-disk)), when the window comes back to the front more than five seconds after the last time, and on Git ▸ Refresh Git Status. Never as text is typed, and never waited for: what was known stays on screen until the answer arrives. Without git on `PATH`, or for a repository git refuses, nothing is shown.

**A file's changes.** Show Changes (`Ctrl+K Ctrl+D`, Git ▸, or a right-click on the file or in the editor) puts a file's changes against HEAD in the document pane's place (`app_changes.cpp`): `cat-file -p` gives HEAD's text, which is set beside the document as it is in dde, unsaved edits and all — or, for a file HEAD lacks, beside nothing. `diff::side_by_side` lines the two up off the UI thread with Myers' algorithm over what both do not share at their ends, giving up past 2,000 edits and showing the rest as replaced: a line both keep sits across from itself, a line replaced across from its replacement with what changed in it marked, and a line only one side has across from a gap. `diff_view` draws them as VS Code's side-by-side diff does, HEAD on the left, each side highlighted as its file is, with line numbers, removals red and additions green, and down its right edge a map of where the changes are, pressed or dragged to scroll there, as wide as libdesktop's narrowest bar along a window's edge (`scrollbar::min_edge_width`) so that the window's resize border leaves most of it to press. The header says which side is which and counts what changed; the message bar names the keys. `Alt+F5` and `Shift+Alt+F5` step through the changes, wrapping; `Escape` goes back to the editor, and a double-click or `Enter` opens the editor at the line. Choosing another file while they show shows its changes, as reviewing file by file wants, and a file with none to show — outside every repository, never saved — goes back to the editor. They are read again when the document is reloaded and when git's status is, so a commit made elsewhere is seen; the same file's changes read again keep their place. Nothing edits while they show: the text-editing commands are off, and `F3` and `Ctrl+F` wait for the editor. Compare with Disk shows a document beside its file as it is on disk in the same view, the left side's title saying `(on disk)` ([Changes on disk](#changes-on-disk)); it belongs to the one document, so choosing another goes back to the editor.

Goal 3 is about the project's own code — `dd.ps1`, `.dd` and `dd.psd1`'s commands — which dde runs only when asked; git is the user's own tool, run with fixed read-only arguments, and never in a folder without `.git`.

## dd integration

dde builds nothing itself. It runs the project's own dd — the vendored `dd.ps1` in the repository dd runs in, which is the root folder unless the folder is a [workspace](#dds-repository) — and shows what dd prints. Nothing here is a linked dependency: `pwsh` and the toolchain dd drives are the user's own. dd's commands and exit codes are documented in [its CLI reference](https://github.com/ZacWalk/dd/blob/main/docs/cli.md#commands).

### Discovery is data only

When dd's repository holds `dd.ps1` and dd's `.dd` folder, the dd menu comes alive. When it also holds `dd.psd1`, `dd::manifest_probe` reads it — as data — with `pwsh -NoProfile -NonInteractive` running `Import-PowerShellDataFile -LiteralPath ./dd.psd1 | ConvertTo-Json` from the repository. No path is spliced into PowerShell source, and `Import-PowerShellDataFile` refuses anything that is not a literal, so a manifest with code in it is reported as unreadable, not run.

`dd::parse_manifest` is a pure function from that JSON to a `dd::project`: the project's name and default target; each target's id, kind, test label and whether it runs on this host; and each command's name, description, effects, dry-run support and parameters. `ConvertTo-Json` writes a one-element list as the element itself, so every list also accepts a single value. Names are held to dd's own rules, which also means a name can never be mistaken for an option. A manifest that cannot be read leaves dd's own verbs, not an error.

The probe has a runner of its own, so reading the manifest never waits behind a build. It runs when the folder is indexed, when dd moves to a repository whose `dd.psd1` it has not read, again when `dd.psd1`'s timestamp has moved — after a refresh, or after saving it in dde — and on dd ▸ Refresh dd. A reply about a repository dd has moved away from is kept for that repository and changes nothing on screen.

### One execution path

A vendored dd command is

```text
pwsh -NoProfile -NonInteractive -File <repository>\dd.ps1 <verb> <args...> --non-interactive
```

run as an argument array with the repository as its working directory — never an assembled shell string, never `-ExecutionPolicy`. `dd::command_line` is the only place that builds one. `tools::runner` runs one at a time; another request waits its turn in a bounded queue, and a full queue is reported, not dropped silently. A modified document prompts save, discard or cancel before anything runs, so a build never compiles stale text, and Clean and project commands that write ask every time. Stop ends `pwsh` and every process it started — libdesktop runs it in a Windows job object, or on Linux a process group of its own — and drops anything waiting.

Run builds the chosen program and waits for it to exit, dimmed meanwhile so a second press cannot queue another launch; once it exits, dd's exit code and last lines reach the Output pane.

### The menu and its keys

| dd menu | Runs | Key |
|---|---|---|
| Build | `build <configuration>` | `F7`, `Ctrl+Shift+B` |
| Test | `test`, with `--label <label>` when one is chosen | `Ctrl+Shift+T` |
| Run | `run <target>`: waits for the default target, else the only runnable one, to exit | `Ctrl+F5` |
| Run Target ▸ | the same for each runnable target, when there is more than one | |
| Stop | the running command, and any waiting behind it | `Shift+F5` |
| Configuration ▸ | Debug, Release or Both, for Build and Clean; remembered, Debug by default | |
| Test Label ▸ | All, or one of the targets' test labels | |
| Project Commands ▸ | each command `dd.psd1` declares | |
| Format | `fmt` | |
| Clean... | `clean <configuration> --yes`, after asking | |
| Doctor, Targets, Dependencies | `doctor`, `targets`, `dep list` | |
| Choose Repository... | which repository dd runs in, in a workspace | |
| Refresh dd | reads `dd.psd1` again | |

Next and Previous Diagnostic (`F8`, `Shift+F8`) are in Go ▸.

A target is runnable when it is not a library and dd builds it for this host, `x64-windows` or `x64-linux`: its platforms name the host, or, where it lists none, dd's default does — a GUI target on Windows alone, any other on both. dd builds no GUI target on Linux, so there a GUI target offers nothing to Run, and dd builds and tests a project only when one of its targets is for Linux; for one of GUI targets alone, dde's own among them, it says so in the Output pane. Run is disabled for a project with nothing runnable. A project command runs on the hosts its platforms name, on both when it names none. A project command declared `effects = 'read'` runs as it is. One that writes asks first and passes `--yes`, and when it supports `--dry-run`, No previews it instead. dde never asks for a parameter's value, so a command with a parameter it cannot fill — no default, and either required or more than a flag that can stay off — is shown disabled with what it needs, `layout (needs --width, --dump, --file)`, to be run from a terminal. Generated items take no key, so no manifest can add a conflict.

Without dd every item is disabled and the menu's first line says why — `No dd.ps1 in this folder`, `dd.ps1 in <repository> is its own script, not dd`, `No repository chosen: choose one in the status bar` — as it does when `pwsh` is not on `PATH`, while `dd.psd1` is being read, and when it could not be. The title bar's dd buttons are dimmed alongside, their tooltips giving the same reason. Build, Test, Run, the targets and the project's commands are in the address box's `>` list too, under the same names.

### The Output pane

The right-hand pane is a read-only `output_view` over a document of its own. Starting a command clears it and opens the pane if it is hidden, without taking the keyboard. The first line is the command, `> dd build debug`; each line follows as it arrives; the last is a summary — exit code, elapsed time, errors and warnings, and any failed Ninja targets. The pane follows the newest line only while its reader is at the bottom, so scrolling up to read an error is not undone by the next line. Each line is coloured by what it is: the command and its summary, dd's own `dd: ` progress, an error or a warning.

The document and its view report to a sink of their own, so output can neither touch the editor's wrap cache nor repaint it. A line costs an append and a splice of the view's per-line arrays, and no layout at all while the pane is hidden. The pane keeps what the runner keeps — the first 2,000 lines, a `... N lines omitted ...` marker and the newest 2,000 — dropping from the middle 500 at a time so that a long build is not a memmove per line. The message bar shows the newest line, behind Ninja's `12/345` progress, which the status bar also shows as a bar; when the command ends, the status bar keeps its summary.

Double-click or `Enter` on a line that names a file opens it at that line and column, with the keyboard in the editor. A file the folder index leaves out — a fetched dependency, a sibling checkout — joins the folder browser rather than moving the root away from the project.

The pane belongs to the open project: opening another folder empties it and forgets its diagnostics, so `F8` cannot lead back into the project it replaced. A command still running when the folder changes keeps its output, and its diagnostics stay rooted where it ran.

### Diagnostics

`tool_output.cpp` turns the merged stream into diagnostics with hand-written matchers over `string_view`, no `std::regex`: MSVC, clang and gcc, the linker, CMake's indented error blocks, Ninja progress and `FAILED:` targets, CTest failures and PowerShell error records. Escape sequences are stripped first, since tools colour their output even when it is redirected. A `note:` attaches to the diagnostic above it, as does the indented block under it — MSVC's `with [ _Ty=int ]` template context belongs to the note it follows. A line that matches nothing is kept verbatim; nothing is ever dropped.

Diagnostics are known as they arrive, so `F8` and `Shift+F8` work while the build is still running. They step through them in both directions, wrapping, select the Output line each came from, and open the file with the caret on the reported line and column. A diagnostic that names no line — a linker error naming an object file — reports in the message bar and moves nothing. When a command finishes, the document on screen is reloaded if the command changed it on disk and it has no unsaved changes.

## C/C++ navigation

Go to Definition (`F12`), Switch Header/Source (`Ctrl+F12`) and Back/Forward (`Alt+Left`, `Alt+Right`) are described with the index behind them in [cpp.md](cpp.md).

## Commands and keyboard

One `std::vector<command_def>` (`app_state::make_commands`) is the single source of truth for the main menu, the title bar's buttons, the address box's `>` list, the enable and check state, the accelerators, an agent's commands and the generated About document. Each entry owns its own lambda; adding a command is one table entry ([AGENTS.md](../AGENTS.md#adding-a-command)). Each makes a libdesktop `ui::command`, named by its `id` — its `command_id` spelled out, `file_open_folder` (`command_name`) — with its keys (`accelerators`, a second binding after the first, and `chord`) and an `update` that brings its enable and check state, and why it is dimmed, up to date wherever it shows or runs. A menu or a button shows a copy of it (`command_menu_item`), found again in the table by its id, which runs what the table's command runs; every command runs through `ui::run_command`. Commands report through the message bar at the top of the document pane.

There is exactly one accelerator dispatcher, `app_state::dispatch_key` (`app_bars.cpp`): it offers the key to the table's `ui::command_set` (`app_commands::set`), which runs the command whose accelerator it is when it is enabled. A disabled command leaves its key to the control with the keyboard, as a disabled menu item does, and the address box hands the dispatcher the keys it has no use for. A chord's first key (`chord`, `Ctrl+K` of `Ctrl+K Ctrl+O`) is no command's own: the set offers each key to its chords first, which take it and wait for a second key, the message bar saying so through the hooks dde gives the chords (`command_set::chords`). A second key no command names says so; `Escape`, or the window losing the keyboard, ends the chord quietly; a modifier alone or the first key repeating is not a second key. Every binding lives in the table, and a test holds every binding unique and no chord's first key bound alone. A view handles only keys the table does not claim — caret movement, `Backspace`, `Tab`. Commands are focus-aware rather than focus-routed: each asks what has focus and acts, instead of re-dispatching a keystroke to another control.

- **Clipboard and delete** (`Ctrl+C`, `Ctrl+X`, `Ctrl+V`, `Delete`, `Ctrl+A`) act on whatever has focus — the editor, the Output pane, the file list, or the search or rename box. An inline edit box wins for copy and cut only when it has a selection, so `Ctrl+C` in the search panel still copies the selected result's path. Switching to another application and back returns the keyboard to the pane that had it.
- **Text-editing commands** (undo, redo, reformat, sort, calculate, spell check) need the text editor: they are disabled while an inline edit box has focus, while a preview is showing and on a read-only document. `document::replace_text` also refuses a read-only document, so no path can bypass the check.
- **Save and Save As** are disabled on a read-only document, and `document::save_to_file` refuses one outright, so a truncated file can never be written back over the original.

`F5` refreshes the focused panel: the search when the search panel has focus, the folder index otherwise. `F3` and `Shift+F3` step through the search results while the search panel shows, and otherwise through the matches of what Find last looked for in the document; `F8` and `Shift+F8` step through dd's diagnostics, or through the search results while the search panel is active, and neither opens the search panel. `Alt+F5` and `Shift+Alt+F5` step through a file's changes while they show. `F2` renames the file or folder a command acts on, in place in the folder browser. `Alt+Z` is disabled outside the editor.

The address box's keys are VS Code's ([The address box](#the-address-box)), as are `Ctrl+K Ctrl+O`, Open Folder, `Ctrl+K Ctrl+D`, Show Changes, `Shift+Alt+R`, Reveal in File Explorer, and `Shift+Alt+C` and `Ctrl+Shift+Alt+C`, Copy Path and Copy Relative Path. `Alt+F` opens the main menu under `…`, as Edge's and Chrome's do, from the editor or the address box alike, and `F11` is Full Screen. Spell check is `Shift+F7`.

Help ▸ About dde (`F1`) generates the authoritative list of commands and their keys from the command table, and Help ▸ Run Tests, which has no key, runs the unit tests into a document; both documents are read-only and never dirty, and appear in the folder browser so you can return to them. The keys the table does not hold:

| | |
|---|---|
| **Caret** | arrows · `Ctrl+←/→` word · `Home`/`End` · `Ctrl+Home`/`Ctrl+End` · `PageUp`/`PageDown` · `Ctrl+↑/↓` scroll only · add `Shift` to extend the selection |
| **Editing** | `Tab` / `Shift+Tab` indent · `Backspace` · `Ctrl+Backspace` delete word left |
| **Zoom** | `Ctrl++` / `Ctrl+-` zoom the editor and the Output pane, and `Ctrl+Wheel` those and the panels, each separately; the main menu's zoom row zooms the editor's text |
| **Read-only views** | arrows, `Home`/`End`, `PageUp`/`PageDown` scroll · `Escape` returns Markdown and CSV to the editor |
| **Output** | `Enter` or double-click opens the file a line names · `Escape` returns the keyboard to the editor |
| **Changes** | arrows and `PageUp`/`PageDown` scroll · `Ctrl+Home`/`Ctrl+End` · `Enter` or double-click opens the editor at the line · `Escape` back to the editor |
| **Panels** | `↑`/`↓` navigate and preview · `Enter` open, or expand or collapse a folder or search group · `Delete` delete · drag rows onto a folder to move them · `Escape` close search, or drop a drag |
| **Address box** | `↑`/`↓` preview a result · `PageUp`/`PageDown` · `Tab` accept it into the box · `Enter` choose · `Escape` back to what was typed, then close |

## Spell check

Three modes — `auto_detect` (the default, active for `.md` and `.txt`), `enabled` and `disabled` — remembered in configuration and toggled with `Shift+F7`. Misspellings are underlined in the editor; right-click offers suggestions and *Add to Dictionary*. The platform checker is created on first use, and spell check is silently inactive when none is available, as on Linux, where libdesktop has none.

## Configuration

`dde.ini` lives beside the executable when that folder is writable, otherwise in the user's temp folder. `app_state::pre_init` names that folder to `platform::use_settings_folder`, so the file is the process's one settings store, which `load_settings` is given: dde reads and writes each value as the type it holds, and libdesktop keeps the window's placement and its crash guard there too. It is written at shutdown, so no command-line mode ever writes it; an agent's session reads it, and libdesktop keeps what the session writes in memory.

| Section | Keys |
|---|---|
| `[]` | `window_rect`, the window placement libdesktop saves |
| `crash` | `gpu_render_active`, libdesktop's crash guard, set while the renderer starts the GPU |
| `Font` | `TextSize`, `ListSize` (8–72) |
| `Splitter` | `PanelRatio` (0.05–0.95, default 0.2) |
| `Output` | `Visible`, `SplitterRatio` (0.05–0.95), `FontSize` (8–72) |
| `dd` | `Configuration` (`debug`, `release` or `both`) |
| `View` | `WordWrap`, `SpellCheck` |
| `Recent` | `Folder`, `Document` |
| `RecentFolders` | `Folder1`–`Folder8`, `Document1`–`Document8` |
| `RecentFiles` | `File1`–`File20`, the files opened most recently, which the address box lists first |

A restored root folder that no longer exists is skipped, and the current directory is used instead. A restored document reopens even when the folder index leaves it out. A file named on the command line opens instead of the restored document, and a folder named opens in place of the restored folder. Which repository dd runs in is not remembered: a workspace opens following the document.

## Command line

| | |
|---|---|
| `dde-64.exe /test` | Run the unit tests to stdout; exit 0 on success, 1 on any failure. |
| `dde-64.exe /spell:<word>` | Print spell-checker diagnostics and suggestions. |
| `dde-64.exe /dd[:<folder>]` | Read the folder's `dd.psd1` — the current directory's by default — through a real `pwsh`, as the dd menu does, and print the project, targets, test labels and commands dde found. Exit 1 when there was nothing to read. Runs no project script. |
| `dde-64.exe /index[:<folder>]` | Index the folder — the current directory by default — as opening it would, then time the address box over it: the index, the catalogs, memory, and a run of typical queries for files and for `#`. The [Workspaces](#indexing) table is its output for `C:\code\apps`. Runs nothing but dde. |
| `dde-64.exe -mcp [-mcp-allow:<tiers>] [-mcp-ui:visible] [<file>\|<folder>]` | Serve [libdesktop's agent mode](https://github.com/ZacWalk/libdesktop/blob/main/docs/agent.md) on stdin and stdout until the client ends its input: the window out of sight — drawn by the software renderer, so a screenshot captures it — unless `-mcp-ui:visible`, on the folder named or the current directory, its place neither restored nor saved and no configuration written. Its commands are the command table's own, named by their ids, `file_open_folder`, `file_save_all`, which its keys, menus and buttons run too, so the session's tiers hold however one is reached; saving and the clipboard need `-mcp-allow:write`, starting what dd built needs `launch`, and Exit, which would end the session, is the user's alone. `wait_until_idle` and a screenshot wait out indexing, git, `dd.psd1`, a file's changes, changes on disk being followed, a search and a run of dd (`app_state::agent_busy`), and `ui_state` says what the window shows: the folder, the document and how it shows, the panel beside it, the Output pane and where the keyboard is (`app_state::agent_view`). `README.md` says how `screenshot.png` is made through it. |
| `dde-64.exe -tool:<name> [name=value ...]` | Call one of the agent mode's tools once and print its result, with no window. |
| `dde-64.exe <path>` | Open a file, or a folder as the workspace, as Open Folder does: `dde-64 .` opens the current directory. Arguments starting with `-` are ignored, and on Windows those starting with `/`; the last plain argument wins. |

The first four, and a tool call, open no window, and none of the switches writes configuration. Both `/x` and `--x` forms are accepted. On Linux the executable is `dde-64`, and a path from the root, `/home/…`, is a file to open rather than a switch.

## Known limitations

- UTF-32 files are not decoded.
- A cell is drawn padded into its column, so dragging selects whole records in a CSV table and whole source lines in a Markdown table. The hex view does not drag-select, though `Ctrl+A` copies it.
- A CSV record is one line: a quoted field with a line break in it draws its second half as a new record.
- Search folds case one codepoint at a time, so `ß` does not match `SS`, and characters beyond U+FFFF compare case-sensitively.
- On Windows dd writes its output in `pwsh`'s console code page, which dde reads as UTF-8, so a non-ASCII character in a build line can arrive garbled.
- `#` finds declarations as the files were when the C/C++ index was last built — on indexing, and as sources change outside dde: an unsaved edit, or one saved from dde, shows after `F5`. `@` reads the document as it is.
- dde changes nothing in a repository: it shows a file's changes against HEAD — not against what is staged — and stages, commits and reverts nothing. A file new to git has no line counts until it is committed.
- On a Windows drive under WSL, git reads every file again for each status, since the index's record of them is Windows git's and a status that writes nothing cannot bring it up to date: half a second to six seconds a repository on `C:\code\apps`, against a few hundred milliseconds on Windows. The counts arrive later; nothing waits for them.
- A workspace's folders that are not repositories are not searched below the levels opened in the folder browser.
- On Linux the folder watcher follows at most 4,096 folders, inotify watching one at a time; beyond them a document's file changing is seen when the window comes back to the front, and the tree on `F5`.
