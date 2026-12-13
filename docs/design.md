# Rethinkify — Design

How Rethinkify is put together and why. [README.md](../README.md) gives a concise overview, [AGENTS.md](../AGENTS.md) holds the rules for changing it, and [cpp.md](cpp.md) describes the high-speed C/C++ parser and reverse index.

## Goals

1. **Built for reading what an AI agent wrote.** As agents write more of the code, the human's work shifts to reviewing it: what changed since you last looked, what in it carries risk, what it touched, and whether the codebase is drifting week by week. Rethinkify pairs the Review queue - everything changed since the checkpoint, what needs eyes first - with visual overviews (Sidebar Overview and Explore), disk-speed polyglot lexical indexing and reverse-indexed search: zero language-server overhead, zero persistent disk cache, and no third-party dependencies beyond libdesktop.
2. **Fast and small.** A file loads once into one immutable buffer and its lines are slices until edited. Indexing, reverse-index construction, `#include`/import graph extraction, parallel search and Explore model builds all run off the UI thread on compact immutable snapshots (CSR symbols + parallel flat-array VByte postings) with bounded memory and sub-millisecond hover/paint.
3. **One obvious mental model.** The title bar leads with **Review (`Ctrl+Shift+G`)**, counting the files left to review, beside **Search** and **Explore (`F4`)**. The left pane is the Review queue, the folder tree - under the health map, recent activity and the projects' rows - or Search/References; the middle pane shows the document, with sticky enclosing scope, minimap radar and the review's marks in its gutter, or a file's changes with the review's findings over them; a finding chosen says on a row over its line what was found and why it needs a look; `F4` opens full-window **Explore**. The editor navigates until Edit is chosen: a name that leads somewhere is a link, Markdown and CSV read as they render, and Back and Forward walk every place the sidebar, a link or Explore went. Every bar and panel is the same neutral grey, so the code, the maps and the findings carry the colour. A project runs, builds and tests in a console window of the system's own, never in a pane.
4. **Nothing hidden.** No background writes, no autosave, no tracking of how it is used, and nothing of the project runs because a folder was opened: a project's commands run only when its Run, Build, Test or Console is pressed, in a console the user watches. Discovery reads manifests, `CMakePresets.json` and CMake File API replies as data; git runs strictly read-only ([Git](#git)); a checkpoint is kept in memory; package registries are asked about new dependencies only once the user turns it on. No local code files are ever uploaded. What does go out is the update check each start makes and, while **Help > Send Crash Reports** is on - as it is unless the user turns it off - a crash report sent automatically by the start after a crash ([deployment](deployment.md), [rethinkify.com/legal](https://rethinkify.com/legal)). Configuration is written at shutdown.

## Layers

```
libdesktop (separate repo)      core, platform, render and ui: values, OS services (a console: open_terminal),
                                drawing, scroll_map, controls, views, completion box, breadcrumbs, fuzzy matcher
        ↑
app.cpp / app_state.h           Application: document index, parallel search, commands, session, workspace
app_review.cpp                  The Review: the baseline, the checkpoint, the queue, notes, the prompt, the trends
app_projects.cpp                The projects the folder holds, and their consoles
app_bars.cpp                    Title bar, status bar, address box, root pane/Explore switcher, one key dispatcher
app_explore.cpp                 Explore orchestration, Sidebar Overview, git history, references, sticky scope, minimap
quick_open.*                    What the address box finds: files, commands, lines, symbols and /index benchmark
workspace.* / git_history.*     Repositories in the folder, read-only git status, numstat and bounded commit history
        ↑
view_*.h / sidebar_charts.*     Panes: document, diff and list views, the Review queue, Explore (F4), the sidebar's overview
review_signals.*                What a change did to functions, tests and error handling, from the texts before and after
review_model.* / deps.*         The queue's order, dependency findings and the prompt; the dependencies a manifest gains
review_audit.*                  /audit: the review run over each repository's recent commits, and its report
trends.* / projects.*           Quality trends over history and the cat-file --batch reader; projects from manifests
explore_model.* / code_model.*  File classification, treemap arena, dependency/include/target graphs, hotspots, timeline
cpp_lex.* / cpp_index.*         High-speed C/C++ lexer, compact CSR declaration & import store, parallel builder
cpp_resolve.*                   Where a C/C++ name leads: locals, members through their types, what the includes reach
lang_parsers.*                  Single-pass parsers & lexical scanners for Rust, C#, TypeScript/JS and Python
reverse_index.* / cpp_refs.*    Compressed parallel-array VByte identifier & trigram reverse index, O(hits) refs
document.* / document_syntax.*  Text model: a libdesktop text buffer with path, encoding and per-line highlighter
cmake_project.*                 CMake presets, File API targets and compile_commands.json includes, read as data
json.* / util.* / calc.h        Leaf utilities
```

[libdesktop](https://github.com/ZacWalk/libdesktop) declares four layers in `libdesktop/core.h`, `platform.h`, `render.h` and `ui.h` (`core::`, `platform::`, `render::`, `ui::`); Rethinkify links `libdesktop::ui`. `app_state` is both the `ui::app` and the `ui::frame_host` of the one window `ui::create_app_frame` makes; `main` makes it on its stack and hands it to `platform::run`. It owns the window, its title bar, status bar, split elements and view controls, each part of the element tree declared after the parts it refers to, so it goes before them; `final_exit` lets the window go before the renderer shuts down. The text buffer, the syntax highlighters and the document, Markdown, CSV, hex and list views are libdesktop-ui's ([docs/ui.md](https://github.com/ZacWalk/libdesktop/blob/main/docs/ui.md)): each `view_*.h` names one locally, and Rethinkify adds only application policy — Escape, zoom and the popup menu, and no status text, as what it has to say shows in the status bar — through `ui::view_context` (`app_views.cpp`). Native input and window events arrive through platform callbacks.

### Threading

Documents, the folder index and the views belong to the UI thread. Loading a file, indexing the folder, searching, matching what the address box is asked and rebuilding the C/C++ index run on libdesktop's background workers, each on a snapshot taken on the UI thread, and hand their result back to the UI thread, through the `platform::executor` `app_state` is made with: `executor::process()`, which is `platform::run_async` and `platform::run_ui`. A worker never dereferences a live `index_item` or `document`, nor `app_state` itself: what it hands back reaches `app_state` through its `platform::ui_scope` (`app_state::in_background`), and is dropped once `app_state` has gone, and a generation number discards a result that a newer request has overtaken. A search reads the latest generation through a block it shares with `app_state`, so a newer search stops it. What outlasts the call that made it in the same way — the address box's results, made on a worker and run once chosen (`app_state::link`), a process's exit, the hook told of each command run — reaches `app_state` through the same scope.

Each `git status` adds one reader thread per pipe inside libdesktop's `platform::spawn_child_process`. They own nothing but a byte buffer: each splits its stream into lines and hands every complete line to the UI thread through `platform::run_ui`, behind a shared cancelled flag, so no callback arrives after the process object is gone. The review and the trends read the baseline's texts through one `git cat-file --batch` per repository, on the worker that reads them, a request and its whole answer at a time, so its pipes never fill.

Opening a document is asynchronous, so anything that depends on the loaded text, such as selecting a search match, is passed to `load_doc` as a completion callback. Most tests make `app_state` with `executor::immediate()`, which runs each piece of work at once; tests of that ordering make it with a `deferred_executor`, which holds the work and runs it on `pump()` as the message loop would.

### Invalidation

Views never repaint directly. They set bits in an atomic mask (`invalid::` in `app.h`), and `platform::app::idle()` applies the layout, scrollbar, caret, list population and repaint they ask for once per pump. Search debounce is separate: `on_search` sets a due time and a short `platform::set_frame_delay`, and `frame_tick()` starts the search when the due time arrives.

A document reports three kinds of change to its host, and the difference is what keeps typing cheap:

- `invalidate_lines(start, end)` — **repaint only**, for selection and caret movement. No layout, no highlighting.
- `lines_changed(start, end)` — **the text changed**: those lines are re-wrapped and re-highlighted.
- `line_count_changed(at, delta)` — **lines were inserted or erased**: the view splices its per-line arrays (wrap offsets, row positions, highlight cookies) by `delta` instead of rebuilding them, so pressing Enter costs the same in a 50,000-line file as in a 5-line one.

## The review

The Review (`app_review.cpp`) is everything changed since the **baseline**: the checkpoint, or HEAD before one is set.

- **The checkpoint.** Set Checkpoint keeps, in memory, each repository's HEAD and the text of every file that differs from it, and marks everything reviewed. The next turn of the agent's work is then read against it: a file it had changed is compared with the text kept, any other with the checkpoint's commit, so the agent's commits since show too. Nothing is written to git, and closing the folder forgets it. Clear Checkpoint goes back to HEAD.
- **Reading the change.** git's status, the files touched by commits since the checkpoint and the files it kept are the candidates; an untracked folder is listed file by file, as a module the agent added is a folder of new files. On a worker, each candidate's baseline is read through `cat-file --batch` and its text from the disk, and a file whose text is the baseline's is dropped. `review::analyse_file` then finds what each change did - functions added, grown or made more complex, tests weakened, errors swallowed, suppressions, stubs, secrets - and `review::analyse_change` what needs the change as a whole: code copied from elsewhere in the folder (through the trigram index), a changed function no test names, an include that resolves nowhere. A manifest's new dependencies are findings of their own. What it looks for and why is in [review.md](review.md). The review is read again 350 ms after git answers about a burst of changes, at most 400 files and 1 MB a file.
- **The queue.** The Review panel (`Ctrl+Shift+G`, `view_list_changes.h`) groups the files: **Needs eyes**, where something above info was found, each finding a row beneath its file; **Skim**; and **Reviewed**, folded. Within a group the files are ordered by what was found, then complexity added, then size of change. Above the queue are the baseline, what changed and two buttons: Set checkpoint and Copy prompt. A file marked reviewed (`Space`) is remembered with a hash of its text, so the agent changing it again puts it back.
- **A file's changes.** Choosing a file shows its changes against the baseline side by side ([Git](#git)), with the review's findings as chips under the header; a chip, `]` and `[` go to a finding's line, with what was found and why it needs a look on a row of its own over the line. `Space` marks the file reviewed and opens the next; `F` writes a note. `F8` and `Shift+F8` step through every finding left, file by file, wherever the keyboard is: in the changes while they show, else in the editor.
- **In the editor.** Choosing a finding in the queue, or `F8`, opens the editor at its line with a row over the line for each thing found there - `Needs eyes: open_string complexity 90, over 15 — too many paths through it to read or test with confidence` - tinted by how much it matters and drawn in the lists' face: no part of the text, which the caret never enters (libdesktop's `ui::line_annotation`). It shows whenever the file does until `Escape`, or another finding, takes it away. The gutter marks the lines changed since the baseline, and a dot where something was found, which shows or hides that row when pressed; the minimap marks both.
- **Notes and the prompt.** A note is typed into the address box, on the line the changes or the caret are at (`Ctrl+Shift+N`, `F` in the changes, the editor's right-click). Copy Prompt puts the notes, each with its place and its line's text, and the findings left in files not yet reviewed, on the clipboard as a prompt for the agent.
- **Dependencies online.** With Check New Dependencies Online on, each new dependency's registry - crates.io, npm, PyPI, NuGet - is asked, once a session, whether the package exists, how new it is and how much it is used: a name an assistant invented, or one registered last week, needs eyes.

## Code Exploration & Visual Navigation

### Sidebar Overview

Above row 0 of the folder browser (`file_list_view`), a prelude that scrolls with the list (`sidebar_charts.cpp`) answers, at a glance, where the code stands and what to do next:

- **Health map**: the workspace as a small squarified treemap, each file a tile by size coloured by Code Health, the files changed since the baseline lit by what the review found in them. The caption says how many files are left to review and what was found; a tile opens its file, its changes where it changed, and the caption the Review queue.
- **Health bands**: one bar of the code's size in each band - healthy, moderate, complex, at risk - and Code Health three ways: where the code changes (weighted by churn), by size, and the worst file. An average alone hides the few files that matter.
- **Activity**: eight weeks of commits, a bar a day, from read-only `git log` (the files' times where there is no history); a day filters the file list to the files it touched, with a chip to clear.
- **Projects**: each project the folder holds, a row with its kind, name and branch, a **Run** button, a **Console** button and a menu ([Projects](#projects)); the document's project is marked. The rows fold under their header, keeping the document's project.

`View ▸ Sidebar Overview` hides the map, bands and activity (`[View] SidebarOverview`); the projects' rows stay.

### Explore Mode (`F4`)

Explore (`view_explore.cpp`, `explore_model.cpp`) fills the workspace area with a two-pane cross-linked overview modelled on Diffractor's Explore view: **spatial/structural lenses on the left**, paired with a **Code Timeline and `ui::scroll_map` minimap on the right**. Hovering either side live-brushes the other in O(1) via precomputed `file_id` bitmasks and `file_days` reverse maps. Back and Forward walk Explore as they walk documents: a folder drilled into, a file pivoted on and a file opened from it each remember where Explore was ([Navigation](#navigation)).

#### 1. Codebase Map (Squarified Treemap)

![Explore Codebase Map coloured by language beside the Code Timeline](images/explore-map.png)

*Codebase Map (Language): 18 repositories laid out as a detail-culled squarified treemap beside the Code Timeline and `scroll_map` minimap.*

- Lays out repositories → folders → files using squarified aspect ratios with detail culling (skipping recursion into folders whose average child area would drop below readable tiles, keeping 60,000+ file workspaces under 0.15 ms per layout) and **code-first weighting** (capping non-code JSON/XML dumps, test fixtures, lockfiles and binaries at 16 KB whenever source code is present so real code always dominates the map).
- Click any folder header or aggregated folder block to zoom into it (`↑ Up` or `Backspace` zooms back out); zooming into a repository in a mega-workspace automatically loads that repository's git status and history on demand while preserving your zoom position across refreshes. Click any file to open it (or its side-by-side diff in `Git` mode).
- Five colour modes with a compact inline legend strip along the bottom: **Language**, **Heat** (log-scaled git churn & commit frequency), **Health** (CodeScene-inspired 1–10 Code Health combining Cognitive Complexity, max nesting, file size, fan-out, Tarjan cycle membership and duplicate blocks), **Git** (Change-Lit Map dimming unchanged silhouettes while highlighting modified files in amber/green, untouched 1-hop blast radius in cyan, and missing test/temporal twins in coral), and **Findings** (the files the review found something in, by how much it matters).

![Explore Codebase Map coloured by Code Health](images/explore-health.png)

*Code Health Map: emerald tiles (9–10) vs amber/coral hotspots where complexity, nesting or coupling concentrates.*

#### 2. Change Observatory (`Changes` Lens)

![Explore Change Observatory Causal Impact Graph](images/explore-changes.png)

*Change Observatory: calm Change Briefing Strip over the 3-column Causal Change Impact Graph (Changed Core → Changed Logic → Blast Radius & Tests), with a Change-Lit Map toggle.*

- **Calm Change Briefing Strip**: summarizes the files changed since the baseline, `+added / −removed`, complexity added, findings, reviewed progress, untouched 1-hop blast-radius files, cycle count, duplicate code blocks, test pairing, and workspace Code Health at a glance.
- **Causal Change Impact Graph**: replaces alphabetical file diffs with a 3-column architectural flow — **1. Changed Core** (high-fan-in headers/interfaces) → **2. Changed Logic** → **3. Blast Radius & Tests** (updated tests in green, missing test/temporal twins in coral, untouched callers in cyan). Clicking a changed node opens its side-by-side diff; right-clicking pivots its 1-hop neighborhood.
- **Change-Lit Map**: toggle between the Causal Impact Graph and the Change-Lit Treemap of the same change.

#### 3. Dependency, Coupling & Architecture Views (`Dependencies` Lens)

![Explore Kahn-sorted Dependency Structure Matrix (DSM)](images/explore-dsm.png)

*Dependency Structure Matrix (DSM): Kahn topologically sorted modules keep acyclic dependencies strictly in the lower-left blue triangle while exposing any circular dependency or layering violation in red above the diagonal.*

Five scopes keep even massive codebases free of hairballs (with Tarjan SCC cycle highlighting, Lakos NCCD, Instability $I$, inline color legends, and suffix-preserving labels for long dotted names):

- **`Includes` / `Imports`**: top 36 workspace files stratified into 3 balanced columns (core headers/modules → bridge files → high-fan-out consumers) built from `#include`, Rust `mod`/`use` (resolving `mod.rs`/`lib.rs` and parent modules), C# `using` (matched against indexed `namespace` declarations), TypeScript `import`, and Python `import` edges. Generic filenames (`mod.rs`, `lib.rs`, `index.ts`) are qualified with their enclosing module/crate folder.
- **`File`**: focused 1-hop neighborhood of the active document — dependencies on the left, the active file centred, and dependents on the right. Right-clicking (or Shift+clicking) any file node in `Includes`/`Imports`, `Changes`, `File`, `Targets`, `Matrix`, or `Hotspots` pivots this 1-hop view onto that node in place without leaving Explore.
- **`Repos`**: workspace repository-to-repository graph parsed from `cmake/dd-dependencies.json` and `Cargo.toml` path dependencies (supporting depth-2 repository groups such as `apps/*` and `apps-rust/*`); clicking a repository zooms directly into it in **Map** and loads its git history on demand.
- **`Targets`**: connectivity-ranked build targets merging CMake File API `codemodel-v2`, Rust `Cargo.toml` crates, and .NET `.csproj` `ProjectReference` graphs together in mixed workspaces.
- **`Matrix` (DSM)**: $N \times N$ Dependency Structure Matrix sorted by Kahn's topological sort (breaking ties by Robert C. Martin Instability $I = C_e / (C_a + C_e)$). Strictly lower-triangular blue cells verify zero cycles; red cells above the diagonal isolate exact circular dependencies and layering violations.

Hovering any node lights **incoming dependents in amber** ("blast radius: what breaks if this changes"), **outgoing dependencies in blue** ("what this pulls in"), and **Tarjan SCC cycles in red**, while brushing that file's history on the Timeline.

#### 4. Cognitive Complexity × Churn Hotspots

![Explore Size x Churn Hotspots scatter plot](images/explore-hotspots.png)

*Hotspots: log(Cognitive Complexity) on X against log(git churn & edits) — or Size × Cognitive Complexity when git history is not yet loaded — isolating complex, frequently rewritten code files in the upper-right review quadrant.*

#### 5. Trends

Week by week over bounded history (`trends.cpp`): what each week's commits did to the code, read through `cat-file --batch` - complexity added and removed, with a dot for each function left complex or long; duplicate blocks added, and test assertions added and removed; lines changed, and the early churn of lines rewritten within 21 days of being written. A drift shows as bars that keep growing: more complexity added than removed, more duplication, assertions leaving the tests. A week chosen filters the file list to what it touched. At most 200 commits, 40 files a commit and 26 weeks are read, on a worker, when the lens first shows.

#### 6. Code Timeline & Linked Brushing

The Timeline shows beside the Map and Hotspots when turned on (`T`, or its pill in the header).

- **Right Now card**: what changed since the baseline. Hovering lights every changed file on the left lens; clicking opens the Review queue.
- **Chronological stream**: month/year section headers with logarithmic `+added` (green) / `−removed` (red) churn bars and commit summaries, painted and hit-tested via O(log N) binary search over `_tl_rows`.
- **Drag-to-range filtering**: drag vertically across a run of days on the timeline to filter the workspace file tree to every file touched in that date range.
- **`ui::scroll_map` minimap**: renders the whole history down the right edge with a viewport frame and bright brush ticks wherever the hovered left-pane file/folder was modified.

### AI-Era Reading & Review Aids

- **Sticky Enclosing Scope** (`code_edit_view::draw_overlay`): when scrolled inside a function, class or namespace, pins a subtle 1-line breadcrumb enriched with Cognitive Complexity, max nesting and instant reverse-index file reference count (`explore › build_change_briefing (line 921) · cx 131 (nest 5) · 1 file`); clicking jumps straight to its opening declaration. Cached per top visible line with zero per-paint allocation.
- **Enriched Minimap Radar** (`ui::doc_view::set_minimap_markers`): overlays coloured ticks on the editor minimap for the review's findings (by severity, right), lines changed since the baseline (amber, left), lines a reload from disk changed (green, left) and search/reference hits (blue).
- **The Review queue** ([The review](#the-review)): what needs eyes first, with what was found beneath each file, `Space` to mark reviewed and move on, and `Alt+F6` and `F8` to step through files and findings.
- **Reverse-Indexed References (`Shift+F12`) & Go to Test (`Ctrl+Shift+F12`)**: covered in [cpp.md](cpp.md).

## Window layout

```
┌──────────────────────────────────────────────────────────────────────────────────────────┐
│ ◆ Rethinkify  ‹ › ▢     apps › rethinkify › src › app.cpp      ⌕  ⚑ Review 12  ◷   … – □ × │  title bar
├──────────────────┬─┬─────────────────────────────────────────────────────────────────────┤
│ Review|Files|Search│ document pane                                                       │
│ health map       │▓│ text / markdown / csv / hex                                         │
│ health · activity│ │ OR a file's changes since the checkpoint, with the review's findings│
│ Projects ▷ ⌨ …   │ │                                                                     │
│ folder tree      │ │                                                                     │
├──────────────────┴─┴─────────────────────────────────────────────────────────────────────┤
│ ⑂ rethinkify  main · 3 changed  Health 6.9 · cx 52 run_review_job  Ln 1, Col 1  Wrap Navigate Edit │  status bar
└──────────────────────────────────────────────────────────────────────────────────────────┘
```

The window draws its own caption (`ui::frame_style::drawn_caption`), and its two bars are libdesktop's (`ui/app_bars.h`), laid out as Diffractor, Potato and ImageWalker 3.0 lay out theirs (`app_bars.cpp`). There is no menu bar. The window's title names the document and the folder it is worked on in, `app.cpp - apps - Rethinkify`, as VS Code's does.

The text editor and Markdown preview reserve a wide scrollbar for a minimap, as VS Code's: it takes the share of the pane that shows as many columns as the text beside it — at 100% scale never under 48 pixels, at most 104. A visible character is one physical pixel in its syntax colour, muted towards the background (`ui::view_theme::map_color`); spaces, tab indentation and empty lines are blank. The map follows word wrap, samples rows when the document is taller than the track and clips long rows. The thumb shows the visible part, a blue line marks the caret row even offscreen, and a click or drag on the map scrolls without moving the caret. The window paints to the edge; grab its outermost part to resize, or the inside of the scrollbar to scroll.

- **The title bar** (`ui::title_bar`, wired via `ui::make_title_bar`) holds the logo and name; Back and Forward, the navigation history (`Alt+Left`, `Alt+Right`), and Open Folder with the folders opened before; and the centred address box. Search, **Review** - counting the files left to review, so the agent's next turn shows - and Explore sit beside the address, and the main menu (`…`) apart from the window's own buttons. `Alt+F` opens the menu under its button on Windows and Linux (`platform::alt_activates_menu_bar`, via `ui::toolbar::open_menu`); on macOS the global menu bar hosts it instead. In a narrow window Back stands alone on the left and Review alone on the right. Dragging the bar moves the window.
- **The sidebar's tabs** (`sidebar_nav.h`) choose its panel: Review, with how many files are left, Files and Search.
- **The main menu** is built from the command table by `build_menu` ([The main menu](#the-main-menu)).
- **The status bar** (`ui::status_bar`) starts with the document's repository, its branch and how many files have changed; a press lists every repository, one chosen showing in the Files panel with its projects ([Workspaces](#workspaces)). Then what the application has to say, which takes the room the rest leave; while the pointer rests on a link, where a click would go. On the right, the document's Code Health with its biggest reason - pressed, it goes to its worst function, and its tooltip says the complexity its change added - then only what applies to what shows: the caret's place and Word Wrap in the code view once a document is open, **Changes** where the file has some, checked while they show, and the zoom once it is not 100%. Last, at the bar's end where they never move, **Navigate** and **Edit**, the two modes ([Navigation](#navigation)), the one in use checked. The health, the caret and the options give way first in a narrow window. In Explore, only the repository stays.

A button's tooltip is its command's description and keys (`ui::command_tooltips`); a dimmed button says why it is dimmed, as the menu does. The buttons read their enabled and checked state from the command table once per idle pass (`refresh_bar_states`), and are brought up to date only as it changes; after a command runs, from wherever it was run, the bars are brought up to date at once (`ui::on_command_run`). Their symbols, and the menus', come from `src/res/icons.ttf`, a 13 KB subset of the Fluent UI System Icons font (MIT, from [Microsoft](https://github.com/microsoft/fluentui-system-icons)) that ImageWalker 3.0 embeds, cut by `tools/subset_icons.py` (`python tools\subset_icons.py --check` verifies it) and named in `src/icons.h`. The logo, the robot with the light bulb of an idea over its head, is drawn once by `tools/generate_icon.py`: the window's icon at every size, the 128-pixel artwork the title bar shows, `logo.svg`, the whole robot in `robot.svg`, and the installer's pages. A small icon leaves out what would blur, and `python tools\generate_icon.py --check` verifies them all.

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
| View ▸ | Explore (`F4`), Sidebar Overview; Navigate Mode (`Ctrl+Shift+E`), Word Wrap (`Alt+Z`), each checked while on |
| Go ▸ | Back, Forward; Go to File (`Ctrl+P`), Symbol in File, Symbol in Workspace and Line; Go to Definition (`F12`), Find References (`Shift+F12`), Switch Header/Source (`Ctrl+F12`), Go to Test (`Ctrl+Shift+F12`) |
| Review ▸ | Review (`Ctrl+Shift+G`), Show Changes (`Ctrl+K Ctrl+D`); Next and Previous Finding (`F8`, `Shift+F8`), Next and Previous Changed File (`Alt+F6`, `Shift+Alt+F6`), Next and Previous Change (`Alt+F5`, `Shift+Alt+F5`); Mark Reviewed and Next, Add Note... (`Ctrl+Shift+N`), Copy as Prompt; Set and Clear Checkpoint; Check New Dependencies Online, Refresh Git Status ([The review](#the-review)) |
| Project ▸ | Run, Build and Test the document's project, Open Console; then every project, each with its own menu ([Projects](#projects)) |
| Help ▸, Exit | About Rethinkify (`F1`), Check for Updates - and Open Update Downloads while a newer release is out - Send Crash Reports, checked while on, and Run Tests |

A file command acts on what the keyboard is in: the folder browser's one selected row while it has the keyboard, else the document (`app_state::target_item`). Every item has its symbol (`command_icon` in `app_commands.cpp`) and its first keys, a chord as its two keys; About lists every binding. A dimmed item — Clear Checkpoint, *No checkpoint is set*; Go to Definition from the folder browser, *Only in the text editor* — says why in a bubble as the pointer rests on it: the command's `disabled_reason`, from `app_state::disabled_reason`, brought up to date by its `update` as the menu opens. A row's buttons show only their names; their keys and why they are dimmed are in their tooltips. Labels mark their letters as Windows' and VS Code's do, anywhere in a word — `E&xit`, `Save A&ll`; a path or a name a menu shows is passed through `ui::escape_mnemonic`. Submenus are made as they open, so they show what holds then. There is no Settings item, as Rethinkify has no settings to show (`rethinkify.ini` is written as it exits, [Configuration](#configuration)), and no Replace: Find selects each match, which the editor then changes.

Each pane's right-click menu holds what a user reaches for there, each item the table's command with its keys, and Cut, Copy and Paste first where it offers them:

| Pane | Its menu |
|---|---|
| Editor | Cut, Copy and Paste, a row of buttons; Compare with Disk and Reload from Disk when the file changed on disk under unsaved edits; spelling suggestions and Add to Dictionary on a misspelling; Undo, Redo; Delete, Select All, Find...; Go to Definition and Switch Header/Source in a C or C++ source, Add Note...; for a saved file Show Changes in a repository, Copy Path, Copy Relative Path and Reveal. Navigating, where the name under it leads instead ([Navigation](#navigation)) |
| Markdown, CSV and hex | Copy, Select All; Edit the Text in a Markdown or CSV preview |
| Folder browser | New File, New Folder; Show Changes, Reveal, Copy Path — Copy Paths inside a Shift-selected run — Copy Relative Path; Rename..., Delete; Collapse Folders, Refresh, Open Folder... |
| Search panel | on a result Copy Location, then Open Result and Reveal; on a file's header Copy Path, then Expand or Collapse and Reveal; Next and Previous Result; Collapse All, Expand All, Refresh Search, Close Search |
| Review queue | on a file Show Changes, Open in Editor, Toggle Reviewed; Reveal, Copy Path; on a note Remove Note; Next Finding, Next Changed File; Copy as Prompt, Set and Clear Checkpoint; Refresh Git Status, Close Review |
| Changes | Open in the Editor, Next and Previous Change, Close Changes |
| A project's row | Run, Build, Test, Open Console; Edit Run Command..., Reveal, Show in Files |

The divider beside the sidebar is the scrollbar of the panel under the tabs too, as Diffractor's beside its sidebar: one column a scrollbar wide, running the sidebar's whole height and up beside the tabs, which keep clear of it. Its upper part drags the divider, down to where the list's track begins in the lower half, and the track has a blue mark where each selected row is; while nothing scrolls the whole column drags the divider, and the wheel over it scrolls the list (`ui::split_element::bar_scrolls_first`, the panel named with `scrolled_view` by `place_panes`). The Review queue keeps a width of its own, wider than the Files and Search panels', so findings read on one line; dragging the divider leaves keyboard focus where it was.

`view_mode` is the cross product of `view_content` (`edit_text`, `markdown`, `csv`, `hex`) and search panel on or off. What a document shows follows the mode, not the document (`view_content_for`): navigating, Markdown and CSV as they render; editing, their text; binary as hex either way. Switching modes keeps the line at the top of the view, measured by each view's own line heights. `app_state::set_mode` swaps the document pane's control for the matching view and points the left pane at the file list or the search panel; `place_panes` puts the changes in the document pane's place while they show ([Git](#git)).

## The address box

While nobody is typing in it, the address box shows where the document on screen is, as breadcrumbs: the folder Rethinkify has open, then each folder down to the file — in a workspace the repository is the second part. A press on a folder's part lists what that folder holds, folders first: typing filters the list, `Enter` on a folder goes into it and `..` climbs out, and a file opens. A press on the document's own part lists its symbols (`@`). When the bar is too narrow, the key that opens the box, shown at the end, goes first, and then the parts nearest the root give way behind `…`, which lists them. A press beside the parts, or `Ctrl+P`, opens the box for typing.

Typing, it is a quick open in the manner of VS Code's: a list of results drops down under it, and a prefix chooses what it finds.

| Prefix | Finds | Key |
|---|---|---|
| none | Files by name. Empty, the files opened most recently, then the folders opened before and Open Folder.... `name:line` and `name:line:column` open at that place; a whole path opens as it is, a folder's as the workspace | `Ctrl+P` |
| `>` | Every command the main menu offers now, with its key, titled by its menus — `Review: Set Checkpoint`, `Project: Open Console`, but `Go to Line...` rather than `Go: Go to Line...`; a row's buttons are commands each, named by the table. Those run most recently come first | `Ctrl+Shift+P` |
| `:` | A line of the document, `:line` or `:line:column` | `Ctrl+G` |
| `@` | The document's own symbols: its C and C++ declarations from the index, or a Markdown document's headings, in order | `Ctrl+Shift+O` |
| `#` | C and C++ declarations across the folder | `Ctrl+T` |
| `/` | Text in the document: a row for each match, showing its line, in the order of the document, with the first after the caret chosen. Case counts only where the text has a capital in it. Chosen, the match is selected, and `F3` and `Shift+F3` then step through the rest, wrapping, the status bar saying which it is: `Match 3 of 12 for 'name'` | `Ctrl+F` |
| `%` | Text in files: runs the search panel's search for what was typed | |
| `?` | The prefixes, each of which, chosen, goes into the box | |

Open Recent ▸ More... asks the box for the folders opened before, with Open Folder... after them. Add Note... and a project's Edit Run Command... ask it for a line of text.

Files are ranked as VS Code ranks them (`core::fuzzy`): every character of a term must appear in order, and a match scores more at the start of a word, on a camelCase hump, after a path separator or a `_`, `-` or `.`, and for running on from the one before. A match in the file's name outranks one that needs its folder, and one at the name's start outranks both. A query of several words needs all of them, so `libdesktop readme` finds `libdesktop\README.md` among a workspace's eighteen. A word that starts a repository's name lifts that repository's `README.md` and `AGENTS.md` to the top: `rethinkify` offers `rethinkify\AGENTS.md` first. Files opened recently that match lead, under their own heading, followed by up to 60 others, and, in a workspace, any repository whose name a word starts, shown in the Files panel with its projects when chosen.

The keys are Diffractor's address box's (`ui::completion_session`). `Up` and `Down` preview a result in the box without changing what was typed, `Page Up` and `Page Down` move a page, `Tab` accepts the result into the box and asks again, `Enter` chooses the selected result — or, with none, opens what the box says as a path — and `Escape` returns to what was typed, then closes the box. Leaving the box puts back what was typed over a preview. A click on a result chooses it. Keys the box has no use for — function keys, and `Ctrl` and `Alt` combinations other than an edit's own — still reach the command table, so `F8` goes to the next finding while the box is open.

Each keystroke asks the provider its prefix chooses (`quick_open.cpp`), which takes a snapshot on the UI thread — the folder's file catalog, a flat list of relative paths rebuilt only when the folder index changes, and the recent files — and returns a job that matches it on a worker. A generation number drops an answer a newer keystroke has overtaken, and a job that finds itself overtaken stops early. The list keeps the last answer, marked busy, until the next arrives, so typing never waits; on `C:\code\apps` an answer takes about a millisecond for files and five or six for `#` ([Workspaces](#indexing)). `#` reads a catalog of every declaration, copied from the C/C++ index on the worker that builds it; `@` asks the live index, brought up to date with the open documents.

### The shared autocomplete

The address box is libdesktop's box with completions ([ui.md](https://github.com/ZacWalk/libdesktop/blob/main/docs/ui.md#boxes-with-completions)), which other applications use too: `ui::completion_box` — the edit, the results' popup and the editing session, with the keys above — over a `ui::completion_router`, `ui::breadcrumbs` while nobody types in it, and `core::fuzzy` ranking the files. What is Rethinkify's is what the box finds and what choosing does: a provider for each prefix in `quick_open.cpp`, registered with the router, whose jobs read only their snapshot and whose items carry their own actions; and in `app_bars.cpp`, the box swapped with the breadcrumbs as it opens and closes, a crumb's pick, and the address given back to the view the keyboard came from. A change to how the box behaves belongs in libdesktop, with its test there.

## Documents

A `document` is libdesktop-ui's `text_buffer` plus what makes it a file: a path, an encoding, line endings, loading and saving (`document.h`).

- **Loading** reads at most 2 MB. A larger file keeps its first 2 MB, cut at a character boundary, and opens read-only; a truncated document refuses to save, so the rest of the file cannot be lost. A file with a binary extension or binary content opens in the hex view. UTF-16 is decoded to UTF-8 once, on load.
- **Lines** are UTF-8 and slices of the loaded bytes until edited, when they own their text. All coordinates (`text_location.x`) are **UTF-8 byte offsets**, not columns or codepoints; display columns come from a per-line cache that expands tabs.
- **Undo** is a linear list of grouped insert and erase steps with a redo cursor. `undo_group` is an RAII scope that commits on destruction, and undoing back to the last save marks the document clean.
- **Saving** writes a temporary file and replaces the original with it. The encoding found on load goes back out: UTF-16 stays UTF-16 in its byte order, a byte-order mark is kept or left out as it was, and line endings are preserved; a document with none of its own, such as a new one, takes the system's — CRLF on Windows, LF on Linux. Before overwriting, a save checks the file's timestamp and asks if it changed on disk ([Changes on disk](#changes-on-disk)).
- **Residency.** Documents live in the folder index. Switching files never prompts; unsaved documents stay in memory with their undo history and show red in the folder browser. Rethinkify asks to save only when the root folder changes and on exit. Unmodified documents past the 24 most recently opened are dropped and reloaded on demand; modified, read-only and generated documents never are.

Highlighters are libdesktop-ui's (`ui/syntax.h`): per line, carrying a 32-bit cookie from the line before, so an edit re-highlights from where it happened rather than from the top. Their colours are VS Code's Dark+ theme's: control flow apart from other keywords, types, functions, constants, escapes and the names around them each in their own ([ui.md](https://github.com/ZacWalk/libdesktop/blob/main/docs/ui.md)). `document_syntax.cpp` is Rethinkify's choice of highlighter: by extension for text — C++, Rust, Python and PowerShell — Markdown's for Markdown, and the plain one for CSV and hex, which draw their own text.

### Changes on disk

Rethinkify watches the folder it has open, and everything in it, through libdesktop's `platform::monitor_folders` (`app_disk.cpp`). The watcher names the folder each change happened in. One the folder browser leaves out — ignored by a `.gitignore`, or a workspace's folder not yet opened — is passed over; the rest are gathered until 300 ms pass without another, so a build, a checkout or a save made of several writes is acted on once.

- **Open documents.** Each document read from a file is compared with the file's timestamp. One without unsaved edits is read again where it was: the caret and the selection stay, on lines the file still has, the view keeps its scroll, and the status bar says it was read again. Undo starts over, as its steps were taken in the text replaced. One with unsaved edits keeps them, and the status bar says the file changed, once for each change and again whenever the document is chosen; nothing asks in the way. The editor's right-click menu then offers, after Cut, Copy and Paste, Compare with Disk, which shows the document beside its file as it is on disk in the changes' place ([Git](#git)), and Reload from Disk, which asks before taking the disk's; both are in the main menu's File ▸ too. Saving over a file that changed still asks first.
- **Files gone.** A document whose file went is let go where nothing of it would be lost — no unsaved edits, and not on screen. Otherwise it is kept, marked `D` in the folder browser and `(deleted)` in the title, until Save writes it back.
- **The tree.** Each changed folder is listed again off the UI thread, under the `.gitignore` rules the index applies there, and what came and went is put in place: a new folder arrives indexed with everything in it, a file gone leaves the browser, and the address box and the search shown follow. Some changes are past patching, and have the whole folder indexed again as `F5` does: a `.gitignore` changed, whose rules reach below its folder; a folder come or gone at the top of a folder that is not one repository, as it may be a repository; and a file or folder gone with a document still open in it. Reading the whole folder again keeps a workspace's folders that were opened listed, and each document open in them as it was.
- **git, the review, projects and C/C++.** A change in a repository's files, or in its `.git` — a commit, a checkout or a stash made elsewhere — asks git for the repository's status again, and the review is read again once it answers. A manifest come, gone or changed has the projects found again. A C/C++ source changed, added or removed outside Rethinkify has the C/C++ index built again, off the UI thread; a save from Rethinkify needs no rebuild, since the index reads an open document as it is.
- **Coming back.** The window coming to the front compares the open documents with their files as well, for what the watcher cannot see: a file outside the folder open, or a network share.

## Views

```
view_base                       scroll offset and content extent
├── doc_view                    fonts, message bar, message rows over lines, clipboard, zoom, Escape, document, caret, selection, word wrap, hit-testing, painting
│   ├── edit_doc_view           writable: the document pane, as code_edit_view, navigating or editing
│       └── read_only_doc_view  no caret, no horizontal scroll, word wrap fixed, keys scroll
│           ├── markdown_doc_view
│           ├── csv_doc_view
│           └── hex_doc_view
├── list_view                   rows, selection, hover, keyboard navigation
│   ├── file_list_view          folder tree under the sidebar's overview, inline rename, drag and drop
│   ├── search_list_view        search box, grouped results
│   └── changes_list_view       the Review queue
└── diff_view                   a file's changes since the baseline, side by side, with the review's findings
```

Everything but `diff_view` and the three list panels is libdesktop-ui's, named by a one-line header. A list row is a `ui::list_item`; the panels hang their own object off its `data` — an `index_item` in the folder browser, a search hit in the search panel — and the shared list never looks inside it.

The split between `edit_doc_view` and `read_only_doc_view` keeps the read-only panes predictable: no caret, no horizontal scrolling, no word-wrap toggle, and arrow keys that scroll rather than move an invisible cursor.

## Panes

| Pane | Purpose | Opens with | Leaves with |
|---|---|---|---|
| **Folder browser** | Navigate the root folder; create, rename, move and delete files and folders | default | — |
| **Search** | Live text search across the root folder | `Ctrl+Shift+F` | `Escape` |
| **Text editor** | The code, navigated - its names links ([Navigation](#navigation)) - or edited, the only place text is changed; Markdown and CSV too, while editing | default | — |
| **Review** | Everything changed since the checkpoint, what needs eyes first ([The review](#the-review)) | `Ctrl+Shift+G`, its tab, the title bar's Review | `Escape` |
| **Changes** | A file's changes since the baseline, side by side, with the review's findings ([Git](#git)) | `Ctrl+K Ctrl+D`, Show Changes, a file chosen in the Review queue | `Escape`, `Ctrl+K Ctrl+D`, a double-click opening the editor at the line |
| **Markdown preview** | Read rendered Markdown and follow its links | navigating a `.md` or `.markdown` file | Edit |
| **CSV table** | Read `.csv` as an aligned table | navigating a `.csv` file | Edit |
| **Hex** | Read binary files | automatic for binary content | — |

There are two modes, not a view to choose per document: a Markdown or CSV file reads as it renders while navigating and as its text while editing.

### Folder browser

Click or arrow-key to preview a file, with focus staying in the list; `Enter` opens it and moves focus to the editor. Clicking a folder expands or collapses it. A press only selects: a row opens — a file, or a folder opened or closed — as it is let go where it was pressed, so a press that moves a few pixels drags instead. Dragging rows onto a folder, or onto a file in one, moves them there, on disk and in the tree, a document open in them going with them, unsaved work and all; the folder they would go to is outlined as they pass over it, the list scrolls near its ends, and `Escape` drops the drag. Nothing moves into itself or below itself, nor over a name the folder holds already, which the status bar says (`app_state::move_items`). The folder they went to opens to show them.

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

The **Markdown** preview is `ui::markdown_view`. It draws the source, markers and all, laid out from `ui::md`'s parse — headings, emphasis, code, links, lists and tables — so selection works as in the editor and what is selected is what is in the file. A link pressed opens what it names (`app_state::follow_markdown_link`): a file beside the document, or from the repository's root for a path that starts with `/`, at the heading its `#anchor` names (GitHub's anchors, `heading_anchor`); a heading in the same document; a folder, shown in the Files panel; and a web or mail address in the browser, which an agent's session leaves alone. Back returns from each. Typing in a preview says to choose Edit, which its right-click menu offers as Edit the Text.

The **CSV** table is `ui::csv_view`: RFC 4180 quoting, aligned columns under a header row, width-capped columns with wrapped cells and numbers right-aligned. Copying gives the records as they are in the file.

The **hex** view shows an 8-digit offset, 16 bytes and their ASCII on each row.

## Workspaces

A folder is a **repository** when it holds `.git`, or is a project of its own - CMake, Cargo, a `.sln` or `package.json` beside it. A folder that is not one, but has repositories among its own folders — `C:\code\apps`, whose eighteen folders are each a repository — is a **workspace** (`workspace.cpp`). A folder that is itself a repository is that one repository, and everything below works as it would for one.

### Opening a folder

Rethinkify opens the folder it had open last, or the current directory the first time, or the folder named on its command line, `rethinkify-64 C:\code\apps`. Open Folder... (`Ctrl+K Ctrl+O`, VS Code's chord) asks the system's folder picker — libdesktop's drawn one on Linux — for another, starting at the folder open now; the status bar's folder button, the main menu, the folder browser's right-click menu, the `>` list and the address box with nothing typed in it offer it, and with nothing open the status bar names its keys. A folder's whole path typed into the address box opens it too, and so do Open Recent and the folders opened before that the status bar's folder button lists. Each makes the folder the workspace as starting Rethinkify on it does (`app_state::open_folder`): it asks to save what is unsaved, indexes the folder, finds its repositories and their git status, discovers project configs, finds its projects, puts the folder first among those opened before and reopens the document last open in it. A picker answered as cancelled, as an agent session answers one, changes nothing.

### Indexing

In a workspace each repository is indexed in full under its own `.gitignore` files, as are the files at the workspace's top level. Its other folders — `tmp\`, scratch space and build trees, or `.vscode\` — have no `.gitignore` above them and can hold more than every repository together, so they are listed a level at a time as they are opened in the folder browser, or as a document inside one is opened, and nothing below is read until then. What has been listed is found by the address box and by search like everything else. In the folder browser a repository's row carries its branch, its lines added and removed and how many files have changed, in columns at its end: `rethinkify   main  +120  −45  3`.

Measured with `rethinkify-64.exe /index:C:\code\apps`, Release (see [cpp.md](cpp.md#parallel-multi-core-indexing--real-world-benchmarks) for FFmpeg, libaom, PlatformClients, m365-rust-libs and `C:\code`):

| | |
|---|---|
| Repositories | 18; `.flatpak-builder`, `.vscode` and `tmp` listed when opened |
| Folder index | 3,151 files in 342 folders, 70 ms |
| Address box catalog | ~340 KB, built in 1.7 ms |
| C/C++ + Reverse index | 134,607 declarations, 101,345 unique idents & 69,672 trigrams from 2,021 sources (38.7 MB), parsed in 523 ms total (294 ms I/O+parse at 132 MB/s, 67 ms merge, 150 ms parallel radix reverse index) |
| Working set with all indexes | 102 MB |
| Reverse-indexed Find References | 3.3 ms across 2,021 sources |
| Trigram substring narrowing | 0.053 ms |
| Explore model + treemap | 18.6 ms model build (5,963 include edges, 400 hotspots), 0.06 ms treemap layout |

### Projects

A folder's projects are found off the UI thread from the manifests the folder index lists (`projects.cpp`), reading small text files and running nothing: dd's `dd.ps1` and `dd`, a `justfile`, a `Makefile`, CMake's `CMakeLists.txt` and `CMakePresets.json`, Cargo's `Cargo.toml`, .NET's `*.csproj` and `*.sln`, Node's `package.json`, Python's `pyproject.toml`. Where a folder has several, one wins - dd, then just, make, CMake, Cargo, .NET, Node, Python - so a repository driven by dd is one project, not five. A project nested in a repository is listed below its root's, down to four folders deep, and a subproject CMake or make builds from above it is not listed apart. Each has its run, build and test command lines worked out for the console's shell, PowerShell on Windows and `sh` elsewhere; a project's run command can be replaced (Edit Run Command..., kept in `[Projects]`).

A project's buttons open a console window in its folder through libdesktop's `platform::open_terminal`: Windows Terminal, else PowerShell 7, else Windows PowerShell on Windows; the user's terminal on Linux; Terminal on macOS. Run, Build and Test run their command in it, and the console stays open after; Console opens it with nothing running. A CMake preset that compiles with cl enters Visual Studio's developer environment first (`projects::msvc_prefix`, with the installation `vswhere` finds). The output is the console's: Rethinkify starts the window and nothing else, so nothing a project prints can stall it, and it reads no exit code. The commands are the document's project's in the Project menu and the palette; an agent's session needs the `launch` tier for them.

`/projects[:<folder>]` prints what a folder holds and each project's commands, without a window.

### Git

Rethinkify only reads git, with five read-only commands, each an argument array with the repository as its working directory, and each after the same prefix:

```text
git --no-optional-locks -c core.fsmonitor=false -c core.quotePath=false ...
    status --porcelain=v2 --branch                                            what changed, and HEAD's commit
    diff HEAD --numstat --no-renames --no-ext-diff --no-textconv --no-color   how many lines
    cat-file -p <rev>:<path>                                                  a file's text in HEAD or the checkpoint
    -c diff.renames=false log --no-merges --max-count=500 --numstat ...       bounded commit history & churn
    cat-file --batch                                                          many texts, for the review and the trends
```

`cat-file --batch` runs once per repository while a review or the trends are read, with `GIT_NO_LAZY_FETCH=1` so a partial clone fetches nothing; a commit the history names by an abbreviation is asked for once by name and then by its full name, which git finds at once.

`--no-optional-locks` keeps git from refreshing the index, the one write a read would otherwise make; `core.fsmonitor=false` keeps it from starting a file-system monitor or running a hook the repository's configuration names; `core.quotePath=false` has it write a path as it is, UTF-8, rather than octal escapes. `--no-ext-diff` and `--no-textconv` keep the repository's own diff drivers from running.

**Status.** For each repository with a `.git`, `git::status_runner` runs `status`, then `diff --numstat`, at most three repositories at once; a repository asked about while it runs is asked again once it finishes. `git::status_parser` reads the lines as they arrive: the branch from `# branch.head` and HEAD's commit from `# branch.oid`, and each entry — modified, added, deleted, renamed, copied, a type change, conflicted or untracked — with its path, a rename's new one; porcelain quotes an unusual path, so each entry stays one line, and `git::unquote_path` reads it back. `git::numstat_parser` adds each file's lines added and removed, and `status::finish` sums them into every folder above it. A `numstat` that fails — a repository with no commit yet has no HEAD — still delivers the status, without counts. The folder browser shows what they found in columns ([Folder browser](#folder-browser)), and the status bar the repository's branch and how many files changed.

A repository on a Windows drive as WSL mounts it, `/mnt/c/...`, is a checkout Git for Windows made, with the CRLF working files its default `core.autocrlf=true` gave them. WSL's git, with its own configuration, would count each as changed against its LF blob, so there Rethinkify adds `-c core.autocrlf=true`; git does not convert a file whose blob already holds CRLF, so this only removes line-ending differences, and the counts match Git for Windows'.

Status is asked for after the folder is indexed — on opening it, and on `F5` — for a document's repository after saving, renaming, moving or deleting in it, when the folder watcher sees a change in the repository or its `.git` ([Changes on disk](#changes-on-disk)), when the window comes back to the front more than five seconds after the last time, and on Git ▸ Refresh Git Status. Never as text is typed, and never waited for: what was known stays on screen until the answer arrives. Without git on `PATH`, or for a repository git refuses, nothing is shown.

**A file's changes.** Show Changes (`Ctrl+K Ctrl+D`, Review ▸, a file chosen in the Review queue, or a right-click on the file or in the editor) puts a file's changes against the baseline in the document pane's place (`app_changes.cpp`): the text the checkpoint kept, or `cat-file -p` of the checkpoint's commit or HEAD, set beside the document as it is in Rethinkify, unsaved edits and all — or, for a file the baseline lacks, beside nothing. `diff::side_by_side` lines the two up off the UI thread with Myers' algorithm over what both do not share at their ends, giving up past 2,000 edits and showing the rest as replaced: a line both keep sits across from itself, a line replaced across from its replacement with what changed in it marked, and a line only one side has across from a gap. `diff_view` draws them as VS Code's side-by-side diff does, the baseline on the left, each side highlighted as its file is, with line numbers, removals red and additions green, and down its right edge a map of where the changes are, pressed or dragged to scroll there, as wide as libdesktop's narrowest bar along a window's edge (`scrollbar::min_edge_width`) so that the window's resize border leaves most of it to press. The header says which side is which and counts what changed; under it, the review's findings on the file are chips, each going to its line, and the finding shown has what was found and why it needs a look on a row of its own over its line, across both sides; the status bar names the keys. `Alt+F5` and `Shift+Alt+F5` step through the changes, wrapping; `Escape` goes back to the editor, and a double-click or `Enter` opens the editor at the line. Choosing another file while they show shows its changes, as reviewing file by file wants, and a file with none to show — outside every repository, never saved — goes back to the editor. They are read again when the document is reloaded and when git's status is, so a commit made elsewhere is seen; the same file's changes read again keep their place. Nothing edits while they show: the text-editing commands are off, and `F3` and `Ctrl+F` wait for the editor. Compare with Disk shows a document beside its file as it is on disk in the same view, the left side's title saying `(on disk)` ([Changes on disk](#changes-on-disk)); it belongs to the one document, so choosing another goes back to the editor.

Goal 4 is about the project's own code — its run, build and test commands — which Rethinkify starts only when asked, in a console; git is the user's own tool, run with fixed read-only arguments, and never in a folder without `.git`.

## CMake as data

`cmake_project.cpp` reads what CMake wrote, never running it: `CMakePresets.json`, `CMakeUserPresets.json` and their `include` files in pure C++ — resolving `inherits`, `hidden`, `condition` (`${hostSystemName}`, `equals`, `inList`, `anyOf`, `allOf`, `not`), Visual Studio `vendor.hostOS`, and preset macros (`${sourceDir}`, `${presetName}`, `$env{...}`), with `debug` and `release` made up for a `CMakeLists.txt` without presets; the File API's `codemodel-v2` reply in the default preset's build folder, for the Targets graph; and that folder's `compile_commands.json`, whose `-I`, `/I` and `-isystem` folders let `F12` open an external `#include` and index it on demand. Each is read once for a repository and again only when its presets change. A CMake project's Run writes the File API query its build folder needs before the console starts, so a configure leaves the reply Run finds the executable by.

When an external editor or agent modifies a clean open file on disk, Rethinkify reloads it in place, reports `+N / -M lines` in the status bar, and marks the changed lines in the editor gutter until edited locally. `Alt+Shift+F` runs `clang-format` on the active C/C++ document through the undo stack.

## Navigation

Rethinkify works in one of two modes, which the status bar's **Navigate** and **Edit** buttons, View ▸ Navigate Mode and `Ctrl+Shift+E` switch, and the configuration keeps (`[View] Navigate`, navigating unless Edit was chosen last). **Navigating**, the text does not change - typing, `Backspace`, `Delete`, cut, paste and undo say so in the status bar instead - and Markdown and CSV read as they render. In code, a name that leads somewhere, and an `#include` that resolves, is a link; a word in a comment or a string never is. The pointer over a link underlines it in the accent over a tinted band, and the status bar says where a click would go (`app_state::describe_link`). A click - or `Enter` at the caret - follows it to the most relevant place: from a use to the definition, from a definition to its declaration and back, from a name declared nowhere else to its references, and from an include to the file. A name that could be any of several unrelated things is no link, and `F12` offers each in turn. A right-click offers the rest: Go to Definition, Go to Declaration, Find References, Switch Header/Source, Go to Test, a note on the line, the file's changes, and Edit. **Editing** is the editor it always was, Markdown and CSV as their text. `code_edit_view` (`view_doc_edit.h`) draws the links and refuses the edits; `app_state::link_at`, asked as the pointer moves and answering again for the same word until the text or the index changes, and `follow_link` decide where they go. In C and C++ that is the resolver's to say (`cpp_resolve.h`, [cpp.md](cpp.md#where-a-name-leads)): a local or a parameter leads to its declaration, a member through the type of what it is reached through, and any other name to what the file's includes reach, in the scopes it is written in.

**Back and Forward** (`Alt+Left`, `Alt+Right`, the title bar's arrows, the keyboard's Browser Back and Forward) walk the places the window has been: a document in the editor or its changes, the caret's line or the line the changes showed, the sidebar's panel, and the finding chosen in it; or Explore, with its lens and options, the folder its map was zoomed into and the file whose neighbourhood it showed. A place is remembered before every move the sidebar, a jump or Explore makes - a file chosen in the folder browser, a file or a finding in the Review queue, a search result, quick open, Go to Definition, a link, Switch Header/Source, Go to Test, `F8`, `Alt+F6`, the changes shown or closed; Explore opened or closed, a folder drilled into or climbed out of, a file pivoted on, and a file, its changes, the Review or a span of days opened from it - and going back restores all of it: the panel, its row chosen again, the finding's message over its line, and Explore as it was left. A lens chosen is not a move of its own. Moving somewhere new forgets what was ahead; 64 places are kept, and those whose file has gone are skipped.

Go to Definition (`F12`) and Switch Header/Source (`Ctrl+F12`) are described with the index behind them in [cpp.md](cpp.md).

## Colour and focus

One neutral grey (`palette.h`) colours every bar, panel and field - lighter bars round a darker editor, the address box a darker field set into the title bar - so what carries colour is what is drawn on them: the code's syntax, the maps' health and churn, the review's findings (red for what needs eyes, amber for what is worth a look, blue for a note) and the lines changed (green). One blue marks what has the keyboard and what a click follows: the row chosen in the list with the keyboard (grey in a list without it, so a choice always shows), the underline of the sidebar's tab while its panel has the keyboard, a link under the pointer, and the caret's place on the minimap. The palette is installed in libdesktop's `ui::style` palette and in `view_styles`, the `ui::view_theme` every view is drawn with, whose rows' colours (`row_hover`, `row_selected`, `row_selected_focus`) and `current_line` are set apart from the scrollbars'.

What the application has to say - a match found, where a jump went, why a key did nothing - shows in the status bar after the repository's name; the views draw no message bar of their own.

## Commands and keyboard

One `std::vector<command_def>` (`app_state::make_commands`) is the single source of truth for the main menu, the title bar's buttons, the address box's `>` list, the enable and check state, the accelerators, an agent's commands and the generated About document. Each entry owns its own lambda; adding a command is one table entry ([AGENTS.md](../AGENTS.md#adding-a-command)). Each makes a libdesktop `ui::command`, named by its `id` — its `command_id` spelled out, `file_open_folder` (`command_name`) — with its keys (`accelerators`, a second binding after the first, and `chord`) and an `update` that brings its enable and check state, and why it is dimmed, up to date wherever it shows or runs. A menu or a button shows a copy of it (`command_menu_item`), found again in the table by its id, which runs what the table's command runs; every command runs through `ui::run_command`. Commands report in the status bar, after the repository's name; the views draw no message bar of their own.

There is exactly one accelerator dispatcher, `app_state::dispatch_key` (`app_bars.cpp`): it offers the key to the table's `ui::command_set` (`app_commands::set`), which runs the command whose accelerator it is when it is enabled. A disabled command leaves its key to the control with the keyboard, as a disabled menu item does, and the address box hands the dispatcher the keys it has no use for. A chord's first key (`chord`, `Ctrl+K` of `Ctrl+K Ctrl+O`) is no command's own: the set offers each key to its chords first, which take it and wait for a second key, the status bar saying so through the hooks Rethinkify gives the chords (`command_set::chords`). A second key no command names says so; `Escape`, or the window losing the keyboard, ends the chord quietly; a modifier alone or the first key repeating is not a second key. Every binding lives in the table, and a test holds every binding unique and no chord's first key bound alone. A view handles only keys the table does not claim — caret movement, `Backspace`, `Tab`. Commands are focus-aware rather than focus-routed: each asks what has focus and acts, instead of re-dispatching a keystroke to another control.

- **Clipboard and delete** (`Ctrl+C`, `Ctrl+X`, `Ctrl+V`, `Delete`, `Ctrl+A`) act on whatever has focus — the editor, the file list, the Review queue, or the search or rename box. An inline edit box wins for copy and cut only when it has a selection, so `Ctrl+C` in the search panel still copies the selected result's path. Switching to another application and back returns the keyboard to the pane that had it.
- **Text-editing commands** (undo, redo, reformat, sort, calculate, spell check) need the text editor, editing: they are disabled while navigating ([Navigation](#navigation)), while an inline edit box has focus, while a preview is showing and on a read-only document. `document::replace_text` also refuses a read-only document, so no path can bypass the check.
- **Save and Save As** are disabled on a read-only document, and `document::save_to_file` refuses one outright, so a truncated file can never be written back over the original.

`F5` refreshes the focused panel: the search when the search panel has focus, the folder index otherwise. `F3` and `Shift+F3` step through the search results while the search panel shows, and otherwise through the matches of what Find last looked for in the document; `F8` and `Shift+F8` step through the review's findings - in the changes while they show, else in the editor at the finding's line - or through the search results while the search panel is active. `Alt+F5` and `Shift+Alt+F5` step through a file's changes while they show. `F2` renames the file or folder a command acts on, in place in the folder browser. `Alt+Z` is disabled outside the editor.

The address box's keys are VS Code's ([The address box](#the-address-box)), as are `Ctrl+K Ctrl+O`, Open Folder, `Ctrl+K Ctrl+D`, Show Changes, `Shift+Alt+R`, Reveal in File Explorer, and `Shift+Alt+C` and `Ctrl+Shift+Alt+C`, Copy Path and Copy Relative Path. `Alt+F` opens the main menu under `…`, as Edge's and Chrome's do, from the editor or the address box alike, and `F11` is Full Screen. Spell check is `Shift+F7`.

Help ▸ About Rethinkify (`F1`) generates the authoritative list of commands and their keys from the command table, and Help ▸ Run Tests, which has no key, runs the unit tests into a document; both documents are read-only and never dirty, and appear in the folder browser so you can return to them. The keys the table does not hold:

| | |
|---|---|
| **Caret** | arrows · `Ctrl+←/→` word · `Home`/`End` · `Ctrl+Home`/`Ctrl+End` · `PageUp`/`PageDown` · `Ctrl+↑/↓` scroll only · add `Shift` to extend the selection |
| **Editing** | `Tab` / `Shift+Tab` indent · `Backspace` · `Ctrl+Backspace` delete word left |
| **Zoom** | `Ctrl++` / `Ctrl+-` zoom the editor, and `Ctrl+Wheel` it and the panels, each separately; the main menu's zoom row zooms the editor's text |
| **Read-only views** | arrows, `Home`/`End`, `PageUp`/`PageDown` scroll |
| **Changes** | arrows and `PageUp`/`PageDown` scroll · `Ctrl+Home`/`Ctrl+End` · `]`/`[` next and previous finding · `Space` reviewed and the next file · `F` a note · `Enter` or double-click opens the editor at the line · `Escape` back to the editor |
| **Review queue** | `↑`/`↓` choose a file, showing its changes, or a finding, showing it in the editor · `Enter` the editor there · `Space` reviewed and the next · `Delete` removes a note · `Escape` back to the Files panel |
| **Panels** | `↑`/`↓` navigate and preview · `Enter` open, or expand or collapse a folder or search group · `Delete` delete · drag rows onto a folder to move them · `Escape` close search, or drop a drag |
| **Address box** | `↑`/`↓` preview a result · `PageUp`/`PageDown` · `Tab` accept it into the box · `Enter` choose · `Escape` back to what was typed, then close |

## Spell check

Three modes — `auto_detect` (the default, active for `.md` and `.txt`), `enabled` and `disabled` — remembered in configuration and toggled with `Shift+F7`. Misspellings are underlined in the editor; right-click offers suggestions and *Add to Dictionary*. The platform checker is created on first use, and spell check is silently inactive when none is available, as on Linux, where libdesktop has none.

## Configuration

`rethinkify.ini` lives beside the executable when that folder is writable, otherwise in the user's temp folder. `app_state::pre_init` names that folder to `platform::use_settings_folder`, so the file is the process's one settings store, which `load_settings` is given: Rethinkify reads and writes each value as the type it holds, and libdesktop keeps the window's placement and its crash guard there too. It is written at shutdown, so no command-line mode ever writes it; an agent's session reads it, and libdesktop keeps what the session writes in memory.

| Section | Keys |
|---|---|
| `[]` | `window_rect`, the window placement libdesktop saves |
| `crash` | `gpu_render_active`, libdesktop's crash guard, set while the renderer starts the GPU |
| `Font` | `TextSize`, `ListSize` (8–72) |
| `Splitter` | `PanelRatio` (0.05–0.95, default 0.2), `ReviewRatio` (the Review queue's, default 0.28) |
| `Projects` | `Count`, `Folder1`–`Folder32`, `Run1`–`Run32`: a project's run command where the user replaced the one worked out |
| `Review` | `CheckDependenciesOnline`, off unless the user turns it on |
| `Help` | `SendCrashReports`, on unless the user turns it off |
| `View` | `WordWrap`, `Navigate` (the mode, on unless Edit was chosen last), `SpellCheck`, `SidebarOverview`, `ProjectsExpanded` |
| `Recent` | `Folder`, `Document` |
| `RecentFolders` | `Folder1`–`Folder8`, `Document1`–`Document8` |
| `RecentFiles` | `File1`–`File20`, the files opened most recently, which the address box lists first |

A restored root folder that no longer exists is skipped, and the current directory is used instead. A restored document reopens even when the folder index leaves it out. A file named on the command line opens instead of the restored document, and a folder named opens in place of the restored folder. A checkpoint, the notes and what was marked reviewed are not remembered: they are a session's.

## Command line

| | |
|---|---|
| `rethinkify-64.exe /test` | Run the unit tests to stdout; exit 0 on success, 1 on any failure. |
| `rethinkify-64.exe /spell:<word>` | Print spell-checker diagnostics and suggestions. |
| `rethinkify-64.exe /projects[:<folder>]` | List the projects `<folder>` holds - the current directory by default - and the commands that run, build and test each, as the Files panel finds them. Runs nothing. |
| `rethinkify-64.exe /index[:<folder>]` | Index the folder — the current directory by default — as opening it would, then time the address box over it: the index, the catalogs, the reverse index, memory, Explore model and a run of typical queries for files, `#` and lexical references. The [Workspaces](#indexing) table is its output for `C:\code\apps`. Runs nothing but Rethinkify. |
| `rethinkify-64.exe /audit[:<folder>] [/commits:<n>] [/since:<date>]` | Run the review over the recent commits of each repository `<folder>` holds - 30 a repository by default, or those since a date git reads - each against its first parent, and print what it finds as markdown ([review.md](review.md#the-audit)). `/audit-json` prints a line of JSON a finding instead. Reads git; changes nothing. |
| `rethinkify-64.exe -mcp [-mcp-allow:<tiers>] [-mcp-ui:visible] [<file>\|<folder>]` | Serve [Rethinkify's MCP server](mcp.md) ([libdesktop's docs/mcp.md](https://github.com/ZacWalk/libdesktop/blob/main/docs/mcp.md)) on stdin and stdout until the client ends its input: the window out of sight — drawn by the software renderer, so a screenshot captures it — unless `-mcp-ui:visible`, on the folder named or the current directory, its place neither restored nor saved and no configuration written. Its commands are the command table's own, named by their ids, `file_open_folder`, `file_save_all`, which its keys, menus and buttons run too, so the session's tiers hold however one is reached; saving and the clipboard need `-mcp-allow:write`, a project's console needs `launch`, asking registries needs `network`, and Exit, which would end the session, is the user's alone. `wait_until_idle` and a screenshot wait out indexing, git, the review being read, a checkpoint, the trends, a file's changes, changes on disk being followed and a search (`app_state::agent_busy`), and `ui_state` says what the window shows (`app_state::agent_view`). `docs/mcp.md` lists Rethinkify's tools (`open`, `document_read`, `document_edit`, `search_files`, `symbols`, `references`, `explore_info`, `code_quality`, `change_briefing`, `review`, `projects`, `git_status`). |
| `rethinkify-64.exe -tool:<name> [name=value ...]` | Call one of the agent mode's tools once and print its result, with no window. |
| `rethinkify-64.exe <path>` | Open a file, or a folder as the workspace, as Open Folder does: `rethinkify-64 .` opens the current directory. Arguments starting with `-` are ignored, and on Windows those starting with `/`; the last plain argument wins. |

The first five, and a tool call, open no window, and none of the switches writes configuration. Both `/x` and `--x` forms are accepted. On Linux and macOS the executable is `rethinkify-64`, and a path from the root, `/home/…`, is a file to open rather than a switch.

## Known limitations

- UTF-32 files are not decoded.
- A cell is drawn padded into its column, so dragging selects whole records in a CSV table and whole source lines in a Markdown table. The hex view does not drag-select, though `Ctrl+A` copies it.
- A CSV record is one line: a quoted field with a line break in it draws its second half as a new record.
- Search folds case one codepoint at a time, so `ß` does not match `SS`, and characters beyond U+FFFF compare case-sensitively.
- `#` finds declarations as the files were when the C/C++ index was last built — on indexing, and as sources change outside Rethinkify: an unsaved edit, or one saved from Rethinkify, shows after `F5`. `@` reads the document as it is.
- Rethinkify changes nothing in a repository: it shows a file's changes against HEAD or the checkpoint — not against what is staged — and stages, commits and reverts nothing. The review reads a file's text from the disk, so a document's unsaved edits are not in it.
- The review's signals are lexical, from the texts before and after: they find what a change looks like it did, not what it does. A finding is a reason to look, not a verdict.
- On a Windows drive under WSL, git reads every file again for each status, since the index's record of them is Windows git's and a status that writes nothing cannot bring it up to date: half a second to six seconds a repository on `C:\code\apps`, against a few hundred milliseconds on Windows. The counts arrive later; nothing waits for them.
- A workspace's folders that are not repositories are not searched below the levels opened in the folder browser.
- On Linux the folder watcher follows at most 4,096 folders, inotify watching one at a time; beyond them a document's file changing is seen when the window comes back to the front, and the tree on `F5`.
