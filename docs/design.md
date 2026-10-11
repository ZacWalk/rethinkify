# Rethinkify design

Rethinkify is a very fast and simple code browser. It serves two tasks: finding and reading code in a workspace of any
number of repositories, and looking quickly through the changes an AI agent proposes. Three choices follow:

- **Reading comes first.** A file opens in **Read**. **Edit** is there for a small fix, not to replace an editor.
- **Speed comes before features.** Opening a file or a folder never waits for an index, git or a comparison.
- **Nothing to set up.** There is no language server, project file or index on disk, and git is only read.

It follows dd's [applications](../../dd/docs/apps.md#the-design-in-brief), [memory](../../dd/docs/memory.md#the-rules)
and [threads](../../dd/docs/threads.md#the-rules) documents; this one holds what is particular to Rethinkify. The agent
mode is in [mcp.md](mcp.md), reviewing a change in [review.md](review.md), and packages, the release check and crash
reports in [deployment.md](deployment.md).

## Browsing speed

Opening a file and searching take priority over building the workspace indexes. The browser keeps recently
used documents in memory, so Back can return to an open buffer without reading it again. In large workspaces,
the [folder listing](#files-on-disk) defers part of the walk until the user expands a folder.

The browser uses different paths for different questions:

- **Where is this name defined?** [Symbol lookup](#the-indexes-and-navigation) checks open documents first,
  then the in-memory index. It recognises declarations without compiling the project or starting a language server.
- **Where does this text occur?** [Find in Files](#search-in-files) reads the files directly, on every core. Extending
  a query can narrow the search to files that already matched.
- **What changed here?** The folder tree uses Git status and line counts. Only the active document needs a
  line comparison for browsing. A [workspace review](#review-checkpoint-and-changes) follows in the background, for the
  title bar's count and its steps between changes.

## The parts

Every file is in `src/`.

| Part | What it does |
| --- | --- |
| `main.c`, `rt_main.c` | The run: `rt_start` and `rt_stop`, the question dialog, and the timers' and jobs' dispatch |
| `rt_app.c` | `rt_app`, the state, and the action codes' ranges (`rt_app.h`) |
| `rt_ui_window.c`, `rt_chrome.c`, `rt_palette.c` | The window's four slots, the title and status bars, the colours |
| `rt_sidebar.c`, `rt_tree.c` | The sidebar's pages and the Files tree |
| `rt_queue.c`, `rt_searchview.c` | The Review page's queue and the steps through its files, and the Search page |
| `rt_cmd.c`, `rt_menu.c` | The command table with each command's agent tier, and the menus |
| `rt_address.c`, `rt_quick.c` | The address box and its prefixes, and quick open's providers and ranking |
| `rt_flow.c` | What is open: opening, loading, saving, reloading and closing documents; Back and Forward; focus and zoom |
| `rt_doc.c` | A document: its buffer and record, reading a file into it and writing it back |
| `rt_docview.c`, `rt_csv.c`, `rt_find.c` | The documents pane (editor, Markdown, hex, CSV table), and Find in the document |
| `rt_edit.c`, `rt_calc.c` | Sort and remove duplicates, reformat JSON, clang-format, calculate; the spell-check mode |
| `rt_diff.c`, `rt_diffview.c`, `rt_changes.c` | Myers' line diff, and Changes: a file against HEAD, the checkpoint or the disk |
| `rt_job.c` | Background work: one strand per kind, tickets, counted inputs, delivery |
| `rt_workspace.c`, `rt_gitignore.c` | The workspace's repositories and their git status, the listing's records, ignore rules |
| `rt_disk.c` | Workspace rescans and directory listings |
| `rt_history.c` | The cross-repository timeline, changed files and read-only diff |
| `rt_git.c` | git's read-only argument lists, and the histories read from `git log` |
| `rt_search.c` | Search in files |
| `rt_cparse.c`, `rt_lang.c`, `rt_keywords.c` | The parsers over libdesktop's lexer: C and C++; Rust, C#, TypeScript, JavaScript and Python; C and C++ keywords |
| `rt_index.c`, `rt_index_build.c`, `rt_index_query.c` | The symbol index, and its overlay of open documents |
| `rt_rindex.c` | The reverse index: which files hold an identifier |
| `rt_refs.c` | Find References, a file's test file, and a header's source counterpart |
| `rt_resolve.c`, `rt_resolve_nav.c`, `rt_resolve_query.c` | Go to Definition, and the links in the code view |
| `rt_review.c`, `rt_review_model.c`, `rt_reviewinputs.c` | The review, its snapshot and model, notes, reviewed marks, the checkpoint |
| `rt_projects.c`, `rt_cmake.c`, `rt_toml.c` | Project detection; CMake presets, File API replies and include folders; the TOML reader for Cargo and Python manifests |
| `rt_mcp.c`, `rt_cli.c` | The agent's tools; the command line and the console modes |
| `rt_settings.c`, `rt_updates.c` | Settings and recent lists; the release check and crash reports |
| `rt_seams.c`, `rt_proc.c` | The seams to processes, consoles, the network and the window; running a program |
| `rt_alloc.c`, `rt_path.c`, `rt_code.c` | The allocator and packed blocks; path rules; a file's category and language |
| `rt_util.c`, `rt_sys.c`, `rt_sort.c` | The host's facts, conversions between sys and dd types, a stable sort |

## Bars

The title bar holds **Back**, **Forward** and **Up**, the address box, the previous and next change, **Code** and
**History**, and the menu. The bar on both sides of the address is left free to drag the window by, however narrow the
window is. The status bar holds the folder's menu, the branch, the message, the zoom, the position, the **Changes** menu
(**Markers**, **Inline**, **Side by side**), and **Read** and **Edit**. Word wrap and the rest are in the menus and the
command palette.

The address box shows the document's path from the workspace's folder on. A path that does not fit loses its first
folders and keeps the file's name. A click selects the whole path, so typing replaces it: a name finds a file, and
`>` `:` `@` `#` `/` `%` `?` ask for the rest. Escape puts the path back. **Up** selects the document's folder in the
Files tab, and then the folder above it.

The two arrows go to the next and previous change, bring it into view, mark it at its margin and give it the keyboard.
Past a file's last change comes the first of the next file in the review queue, and past the last file, the first. A
file whose changes show as markers opens them inline, since a marker cannot show what was removed. The count between
the arrows is the document's place in the review queue, or how many files changed when the document is not one of them.
It reads **No changes** when there are none, and the group is hidden only when no folder of the workspace is in a git
repository, or the window is too narrow. The arrows have a ground, as a push button has, so that they look pressable.

In History the arrows go on from a commit's last file to the next older commit, and stop at the oldest and the newest.
The count is the file's place in its commit. The address box shows the commit, and what is typed there finds one by its
subject, author, repository or the start of its hash. It searches the commits listed; **Load older commits** lists
more and goes to the first of them.

`rt_bar_fit` budgets each row in logical units on resize and when its contents change. It starts with the full
controls each time, then takes the compact alternatives in table order. The title keeps the address box, the logo, the
menu and the window buttons; the changed files, Forward and update downloads remain in the menus. The status bar
drops repository details, zoom and the position first.

With no document open, the documents pane offers **Open Folder** and the recent folders other than the open one.

## Data

- **The state.** `rt_app` is one static object in `rt_app.c`, returned by `rt_state()`: the settings, the session's
  recent lists, the open documents, the jobs and the settings store, then one member per module, each defined in its
  module's header. Some modules keep file-scope statics too: view caches and hover state (`rt_sidebar.c`,
  `rt_diffview.c`), the queue's folds (`rt_queue.c`), the
  review's and checkpoint's job contexts (`rt_review.c`), the console modes' arenas (`rt_cli.c`), the installed seams
  (`rt_seams.c`) and the reverse index's shared builder (`rt_rindex.c`). All of it belongs to the UI thread, but for
  what [Threads](#threads) names.
- **Memory.** Everything comes from `rt_alloc()`: sys's heap in the program, a tally in a test (`rt_alloc_use`). A
  member owns its arenas and its blocks ([memory](../../dd/docs/memory.md#arenas-scratch)).
- **Packed blocks.** What a job delivers, most of what it reads, and what a module keeps as a whole is one packed
  block from `rt_alloc()`, most made by `rt_pack`, each freed by `rt_block_free`: a `dd_block` header (magic, version,
  size and tag), then data reached through offsets, with no pointer inside
  ([memory](../../dd/docs/memory.md#packed-blocks)). Each kind has a four-letter magic in its source, such as `RIDX`
  the index, `RREV` the review and `RWSP` the repository table. The readers of the index and the reverse index check the
  magic before they read.
- **Results replace, never patch.** A delivered block replaces the one before it whole, and the views an accessor
  returns into it last while it does ([memory](../../dd/docs/memory.md#results)).
- **Documents.** `rt_docs` holds at most `RT_RESIDENT_DOCUMENTS` (24) documents, with a use clock. Opening one more
  closes the least recently used document that is neither edited nor active; when there is none, the open is refused
  (`DD_LIMIT`) and the user is asked to save one first. A document is two allocations that live and die together: its
  `txt_buffer` (one growable block for the line index and the bytes, and an undo arena) and its record, in an arena of
  its own, with the path, encoding, line endings and flags. Nothing is allocated per line, keystroke or undo step.
- **Counted inputs.** An `rt_input` is a block and a reference count, made, retained and released on the UI thread
  only ([memory](../../dd/docs/memory.md#references)). A job started with an input owns one reference until
  `rt_job_take` releases it, so the block outlives the run; a module that keeps the block too retains its own. A
  module keeps its runs in a ring of `RT_JOB_QUEUE_MAX` slots, run n in slot n modulo the size: the queue refuses a run
  beyond that many untaken, so a slot is free (`rt_input_is_free`) by the time it comes round.
- **Index versions.** Reverse postings are used only after both builds from the same ordered source list land.
  The symbol index and the reverse index keep their builds in a fixed table of
  `RT_INDEX_VERSIONS` (64) inputs. The state holds a reference to the newest; a job that reads an index (a search for
  references) retains the version it started with, so a build can land while an older one is read, and the older
  block is freed with its last reference. A build that finds no free version is dropped. The checkpoint keeps its
  sets the same way, in three inputs: the current one, the one a running review may still read, and the one being
  installed.
- **Strand-only storage.** A few members hold storage that only their kind's job uses: the load's `flow.scratch`,
  the Changes run's `scratch` and `proc`, the two indexes' builders and the overlay parser's worker. A kind runs one
  job at a time, so these need no lock.
- **What lasts between runs.** Settings, the window's place, recent lists and the run commands set for projects
  (`[Projects]`) are in `rethinkify.ini` beside the program, or in the data folder when the program's folder cannot be
  written (`PF_DATA_BESIDE_PROGRAM`, through `pf_settings()`); libdesktop keeps an agent session's changes in memory.
  On close, Rethinkify saves the workspace, active file, expanded folders, sidebar widths, diff layout and divider.
  The app icon and the status bar's folder button list recent workspaces. **Recent Workspaces and Files** in the main
  menu also lists individual files.
  Notes, reviewed marks and the checkpoint last for the run.
- **Read** remembers the status bar's Changes choice. **Markers** shows new and changed lines in the margin.
  **Inline** stacks removals above additions. **Side by side** puts the baseline left of the working file with a
  draggable divider. Unchanged files keep their usual view. **Edit** always uses margin markers.
  The comparison includes unsaved edits and uses Git HEAD regardless of the review checkpoint, or the saved file
  outside Git. The review queue can still compare against its checkpoint.

## Threads

- **The UI thread** runs the views and commands, every `*_job_done`, the timers, the question dialog, quick open,
  Find in the document, saving, the workspace's scan for repositories, Find References and Go to Definition. Find
  References reads the candidate files that are not open, at most 4 MB each, and Go to Definition reads and parses the
  headers outside the index that a build's include folders lead to: both read files on the UI thread.
- **Jobs.** Each `rt_job_kind` has a strand on sys's task scheduler, which has as many threads as there are kinds: a
  kind runs one job at a time, in the order they were started, and delivers in that order
  ([threads](../../dd/docs/threads.md#where-work-runs)). The scheduler serves ready strands by their kind's priority
  (`priority_of`): search, load, Format, History and Changes first; then symbols, git status, the review, the disk,
  projects and the checkpoint; then the two indexes; the release check and the crash sender last. Search and the two
  indexes spread their work over `jobs.pool`, sized to the CPU count. The pool takes one dispatch at a time, so they
  take turns on it.
- **What crosses.** Inbound, a job reads the context the UI thread filled before starting it and leaves alone until
  the result is taken: a packed snapshot (documents' text, paths, the listing), the index versions retained for it,
  and handles to the pool and its kind's own storage. Beyond that it reads only the installed seams, which only the UI
  thread sets, and `rt_state()->jobs`, through which it delivers. Outbound, `rt_job_deliver` queues one packed block,
  or null, under the kind's mailbox lock and posts `RT_POST_JOB_DONE`, with the kind as its value, through the `post`
  seam ([threads](../../dd/docs/threads.md#posting)).
- **Taking.** `rt_on_job_done` takes every waiting result of the kind, oldest first, and hands each to the module's
  `*_job_done`, named in `rt_main_job_done_of`. A shell timer drains the mailboxes every 500 ms in case the window
  refused a post. A work that returns without delivering is delivered null; a second delivery stops a debug build
  and is freed in a release one. The deferred runs - search's debounce, the review and the changes -
  arm and disarm their shell timers through `rt_ui_timer_arm` and `rt_ui_timer_disarm`, which keep the flag each owns in step.
- **Currency.** A ticket is a kind and a generation; 0 is never issued. Each handler frees a result that is not
  current ([threads](../../dd/docs/threads.md#currency)). Most ask `rt_job_is_current`, whether the ticket is the
  newest of its kind, and a module that records the generation it started (the overlay parser, the two indexes,
  History, search and project detection) compares that too, so a detection still running when
  the folder closes is dropped. The review and the checkpoint compare only their own
  generation. A document comparison checks its generation, active path and buffer revision. A load is dropped when a newer
  load of its path waits (`superseded`). The listing and
  a status run must also answer `workspace.generation`, which each scan for repositories advances.
- **Posting from another thread.** `rt_ui_post` loads `shell.docs_generation`, the one atomic, and passes it to
  `pf_post` with the title view, the token and the value. Opening the window sets it and the title view's close clears
  it, so a post after the close answers `DD_NOT_FOUND`, and libdesktop drops a post made for a showing that has ended.
- **Locks.** Each kind's mailbox has a `sys_mutex`; the reverse index's shared builder, which the console and tests
  use through `rt_rindex_scan`, has another. Nothing else is locked, because no worker touches live state
  ([threads](../../dd/docs/threads.md#locks)).
- **Stopping.** `rt_stop` answers an open question as Cancel and, when a window exists outside a console mode, saves
  the window's place, the split, the startup folder and document, and the settings. Then
  `rt_jobs_stop` drops waiting jobs, waits for running ones and frees untaken results. Only after that does it free
  what every module holds, leaving each state empty rather than pointing at freed memory.
  The documents and the session go last.

## Documents and undo

- **Loading** is `RT_JOB_LOAD`. `submit_load` packs a request (the path, the place to reveal, the generation, and
  whether it is a reload, a discard, and whether the document holds edits); the job reads the file with `rt_doc_read`
  into a block of UTF-8 text with LF line breaks, at most `RT_DOCUMENT_LOAD_MAX` (2 MB), noting the encoding, the byte
  order mark, the line endings and truncation. `rt_doc_fill` puts the text into the buffer on the UI thread and clears
  its undo. Until that first read succeeds the buffer is read-only. Incomplete UTF-16 and UTF-32 units in a whole file
  fail the read. A binary or truncated document is read-only; a binary one shows as hex.
- **About** opens read-only Markdown in memory, without creating or replacing a file.
- **A load is dropped** when a newer load of its path waits (`superseded`), when its document has closed, or when the
  document took its first edit while the job read the file: the edits are kept. A discard reload is dropped the same way
  when the document was edited after the discard was confirmed (its revision moved on since the request), so only the
  edits the user confirmed are thrown away.
- **A failed read** (the file is gone or unreadable) says so in the message bar and leaves the document's text as it was.
  Reload (File > Reload) first checks the document's file is there; a file that went is said, not read.
- **A reload** compares the old and new text, says how many lines were added and removed, and marks the changed lines
  in the gutter (`rt_doc_set_reloaded_ranges`).
- **Saving** runs on the UI thread (`do_save`, `rt_doc_save`). The text goes out in 64 KB chunks
  (`RT_DOC_WRITE_CHUNK`) into a new temporary file beside the target, named `.rethinkify-`, 16 hex digits and `.tmp`,
  in the document's encoding, with its byte order mark if it had one and its line endings (an automatic one becomes
  CR LF on Windows and LF elsewhere). A new file uses a no-replace rename. An existing target's byte length and CRC32C
  are checked before saving and again after flushing the temporary file, before `sys_path_replace`. Save As refuses
  another open document's path. A save as from `document_edit` is checked first (`rt_flow_save_preflight`): a path that cannot
  be saved to fails before the text changes. A successful save marks the current undo position as clean. A failure
  deletes the temporary file and leaves the old one whole. A read-only document is never written back
  (`DD_ACCESS_DENIED`). Save All, including **Yes** when closing or switching folders, stops on a file changed
  externally. Save that file individually to review the conflict or confirm an overwrite.
- **Undo.** Each edit command of `rt_edit.c` (Sort & Remove Duplicates, Reformat JSON, Calculate Selection, Format
  Document) replaces text between `txt_group_begin` and `txt_group_end`, so it is one undo step; JSON already laid out
  makes none.
- **Format** is `RT_JOB_FORMAT`, for the files `rt_code_language_of` takes for C or C++. It packs the active
  document's text, at most 2 MB, and runs `clang-format --fail-on-incomplete-format --Werror
  --assume-filename=<path>` on it through standard input, with a 10 s limit. An answer over 2 MB, not UTF-8, or holding
  a NUL is refused. It is applied only when the active document, its view's generation, the buffer's revision and the
  path are what they were at the start, as one undo step that keeps the caret.
- **Minimap.** Text and source views, commit patches and both comparison layouts keep a minimap on the right, even when
  all rows fit. A pane narrower than 576 logical units gives that width to the text instead. Click or drag to scroll
  without moving the selection. Inline and side-by-side comparisons share one map across both versions. Rendered
  Markdown, CSV tables and hex views use ordinary scrollbars.
- **Sticky scope.** For files with a recognized code language, `rt_docview` reserves a strip above the editor.
  Only the scope button shows or hides while scrolling, so the editor, scrollbar and minimap keep their bounds.
- **Word wrap** breaks between words and indents a continued row as its line is. It applies to text and source, not
  to the comparison layouts, where the command is off.
- **Jumps.** Going to a definition, a search result or a line that is out of sight puts it a third of the way down.

## Spelling

libdesktop's code view checks spelling while it paints, on the UI thread, through the platform's checker
(`ui_host.spelled`): no job is involved. Rethinkify sets each buffer's flag (`txt_buffer_set_spell_check`) from the
`View/SpellCheck` setting: automatic (on for `.md` and `.txt` files, `rt_doc_spell_checks`), on or off. Edit > Spell
Check (Shift+F7) toggles the active document's flag, sets the setting to match and saves it at once. The `/spell`
console mode checks words and suggests corrections through `pf_spell_open`, `pf_spell_check` and `pf_spell_suggest`.

## Search in files

- **The snapshot.** The query is debounced for `RT_SEARCH_DEBOUNCE_MS` (150 ms). The UI thread then packs the
  workspace listing's paths and a copy of every open document's lines; `RT_JOB_SEARCH` searches an open document in
  that copy, as it stood when the search started, and reads every other file from disk.
- **In parallel.** The job hands batches of `RT_SEARCH_BATCH` (16) files to the pool, in rounds. Each batch keeps its
  own hits and a round joins them in file order, so an answer never depends on the timing. A newer query stops the
  one running.
- **Locations.** Search trims indentation and clips long lines for display only. Opening a result and `search_files`
  use the UTF-8 byte column in the original line.
- **The limits.** A file over `RT_SEARCH_FILE_MAX` (10 MB) is skipped, as is one with a binary extension or binary
  bytes. UTF-16 and UTF-32 text is decoded before it is searched; the answer stops at `RT_SEARCH_RESULTS_MAX` (5000)
  hits and says it is capped.
- **Narrowing.** A query that extends the shown one searches only the files that one hit, while the content is as
  the shown results read it: the search's `content_generation` is unchanged, and so is every open document's path and
  text revision. A document's load or reload, a manual refresh, a new listing and the Search page's
  Refresh advance the generation; an edit changes its document's revision. Either makes the next search read every
  file.
- **Refusal.** A search the scheduler refuses changes nothing shown: the query stays due, and the timer tries it again
  after the debounce.
- **The query's text.** The query and the texts of the shown and running searches share one arena. Once it takes a
  second chunk, the texts in use move to a new arena and the old one is freed, so typing in the box holds no more.
- **No index.** A search for text reads the files. A search for references first asks the reverse index which files
  hold the name.
- **Currency.** An answer carries its generation; one that is not the newest is freed.

## The indexes and navigation

- **One lexer.** Colouring, the parsers, the reverse index and Find References read the same tokens, from
  [libdesktop's lexer](../../libdesktop/docs/text.md#the-lexer), so a comment or a string is the same thing to all of
  them. `rt_code_syntax_of` picks a file's language. More languages are coloured than have symbols: Go, SQL, CSS,
  shell, PowerShell, CMake and the data formats are coloured only.
- **The symbol index** (`RT_JOB_INDEX`) holds the file table, symbols, names and includes of every file the listing
  gives a language, from `rt_cparse` for C and C++ and `rt_lang` for the rest. A file over 4 MB is not indexed. A
  build of `RT_INDEX_PARALLEL_MIN` (32) files or more is parsed in batches of `RT_INDEX_BATCH` (8) on the pool.
  The parsers recognise declarations, not complete language grammars. For example, the C parser records
  function-pointer aliases and fields but does not expand macros or type-check a translation unit.
- **Conditional code.** Code under `#if 0`, or C#'s `#if false`, gives no symbols. Where the branches of an `#if` each
  open the same brace, the parser counts it once, so what follows keeps its scope.
- **The overlay** (`RT_JOB_SYMBOLS`) is the declarations of the open documents that are whole (not binary or
  truncated, with a language), parsed from their text as edited. Queries read the overlay first, so a symbol in an
  unsaved edit is found before its file's indexed copy.
- **The reverse index** (`RT_JOB_REVERSE`) holds identifier postings: which files hold an identifier, in every
  language with a parser.
- **Find References** (`rt_refs_find`) finds a name's uses in every language with a parser. The agent's `references`
  tool runs it on the UI thread; the command runs the same scan as a search. It reads every open document in the text
  it has open, even when that text is empty (`has_text`, from `rt_doc_text_copy`), and from disk, at most 4 MB each,
  the files the postings name for a name of two characters or more, or every indexed file otherwise. A use is an
  identifier token. It keeps at most `RT_REFERENCES_MAX` (2000), the active file first, then the same language and
  repository, then either, then the rest. On the UI thread it reads at most 1000 files and 32 MB from disk; the
  files past that are skipped and the answer says its limit was reached.
- **Go to Definition** (F12, `rt_resolve_definition_at_caret`) resolves a C or C++ name to a local of the enclosing
  function, a member through its object's type, a name the includes reach, or a guess, from the index, its include
  tables and the overlay. An include resolves beside its file, else to the indexed file whose path ends with the name
  and shares most of the includer's path (`rt_resolve_include`). F12 again steps to the next candidate. On the UI
  thread it reads CMake's presets and File API replies for include folders, and parses the headers outside the index
  they lead to, at most 4 MB each. For Rust, C#, JavaScript/TypeScript and Python the resolver looks up indexed
  definitions in the same language, including open document overlays.
- **Rebuilds.** A landed listing rebuilds both indexes from its files with a language, and detects projects.

## Files on disk

- **Refresh** (`F5`, `rt_flow_refresh_focused`) rediscovers repositories, requests status and a listing, and
  refreshes the visible timeline. Repeated requests coalesce. Search waits for the listing and open-file reads.
- **Open files** are verified one at a time on the load strand, active file first. A length and CRC32C fingerprint
  checks the raw bytes alongside the encoding, byte order mark, line endings and truncation even when timestamps match.
  Timestamp-only changes preserve the caret and undo history. A changed file reloads unless the buffer has edits, in which case
  the editor keeps them and flags the conflict. A deleted file closes only if inactive and unmodified.
- **The listing** is `RT_JOB_DISK`, from the repository table and the folders the tree has expanded. In a workspace of
  more than 20 repositories, each repository's walk reads 3000 files before the folders below it become lazy: a lazy
  folder is listed when it is opened (`rt_disk_expand`). A listing is applied only when it answers the newest request
  and the workspace's current generation; it replaces the listing, then the indexes are rebuilt (see
  [Rebuilds](#the-indexes-and-navigation)). If collecting index sources fails, both indexes stay in place and the
  failure goes to the workspace log.
- **Build output** is left out: a folder with a `CMakeCache.txt` and no `CMakeLists.txt` is not listed, whatever its
  name and whether or not git ignores it.
- **The sidebar** keeps Files and Search fixed above the active page. Files shows a single workspace tree.
  Detected projects are marked on their folder rows; a project at the workspace root heads the tree.
  Green `+` and red `−` counts show lines added and removed. Select a folder to list its changed
  files, then select a file to open it. A deleted file opens its diff. Back returns to the list.
  Enter or the chevron toggles a folder. **Open Console Here** opens the selected folder, a file's parent, or the workspace
  root if there is no selection. **Copy Path**, **Copy Relative Path** and **Reveal** act on the command target
  (`rt_tree_command_target`): the Files row while the list holds the keyboard, else the active document. A rebuild of the
  tree, which a status refresh causes, keeps a multi-selection by key (`rt_tree_keep_selection`). When a page overflows,
  the lower part of its right divider scrolls and the upper part resizes; when it fits, the whole divider resizes.
- **git status** (`RT_JOB_GIT`) is one run that reads every git repository, or one of them (`rt_workspace_status_repo`:
  after a save or a change in the Files tree, or when a document opens in a repository of unknown status; while a run
  is in flight it reads them all), and delivers one batch. A non-Git root with CMake or Cargo markers still discovers
  Git checkouts directly below it or in groups. The status bar shows the current file's branch as a read-only label, after
  the repository's name where that is not the folder's, or the status error if Git failed. A failed repository does not hide results from other repositories. A
  run of all starts when a folder opens, after Save All, on the refresh commands and the agent tools
  that ask, and when the window is activated more than 5 s (`RT_MAIN_GIT_STALE_MS`) after the last run an activation
  started. A run's table sits in a ring of `RT_JOB_QUEUE_MAX` slots, and a slot still held refuses the run
  (`DD_LIMIT`). A current batch is merged, then Changes and the review are refreshed.

## git and other programs

- **Arguments as a list.** A program Rethinkify reads from gets its arguments as a list: `rt_proc_run` (`rt_proc.h`) for
  git and vswhere, and `sys_process_capture` for clang-format. **Open Console Here** passes an empty command to
  `sys_open_terminal`.
- **git only reads.** Every git argument list comes from an `rt_git_*_arguments` builder in `rt_git.c`: status (`-c
  status.renames=false status --porcelain=v2 --branch --untracked-files=all`), numstat (`diff HEAD --numstat
  --no-renames`), a file's text at a revision (`cat-file -p rev:path`), many files' texts (`cat-file --batch`), the paths changed since a
  revision, and History's log, changed files and patch. Status and numstat share one rename policy: a rename is a deletion and an
  addition in both, so the counts meet the paths. Each starts with `--no-optional-locks`, `-c core.fsmonitor=false` and
  `-c core.quotePath=false`; all but the log add `-c core.autocrlf=true` for a repository under WSL on a Windows drive,
  and the log adds `-c diff.renames=false`. Every git run has `GIT_NO_LAZY_FETCH=1` added to the environment it inherits
  (`rt_proc_environment`), so a partial clone's git fails on an object it lacks rather than fetch it.
- **The seams** (`rt_seams.h`) carry the git runs, vswhere, the folder console, the release fetches, and the posts of
  the jobs; a test installs fakes for them. Format writes to clang-format's standard input, which the `run_process`
  seam has no place for, so it runs outside the seams. The crash sender's job (`RT_JOB_CRASH`) posts its end through
  the `post` seam, and takes its transport as a parameter of `rt_crash_send_pending`.
- **Nothing a project holds runs inside Rethinkify.** Project detection reads manifests and CMake's File API replies
  in `RT_JOB_PROJECTS`. The `projects` tool reports commands but the browser does not run them. Where a
  CMake project's build folder exists and has no codemodel-v2 query, detection writes the empty one
  (`rt_cmake_ensure_file_api_query`) before it reads the replies, so the next configure writes them and the detection
  after it finds the executable. Detection never makes a build folder, so a project's first configure writes no
  replies and Run says that the executable is not known. A repository's own CMake reads write nothing.

## Review, checkpoint and Changes

- **The review** (`RT_JOB_REVIEW`) starts after each batch of git status, once `RT_REVIEW_DEBOUNCE_MS` (350 ms) pass
  without another, and when a checkpoint is set or cleared. The title bar's changed files, the review queue and the
  agent's `review` read the same result, so the count appears whether or not the queue was ever opened.
  The UI thread snapshots the candidates (`rt_reviewinputs_snapshot`: at most `RT_REVIEW_CANDIDATES_MAX` (400)
  changed files) and retains the checkpoint; the job reads the baselines and current texts, at most
  `RT_REVIEW_TEXT_MAX` (1 MB) each, and builds the model: each file's changed line counts and what it is. One review
  runs at a time; a request while it runs is kept and started when it lands. A process takes about 50 ms to start on
  Windows, so each repository's baselines come from one `cat-file --batch` (`rt_git_read_blobs`), and the repositories
  are read at once on `jobs.pool`. What a person does with it is in
  [review.md](review.md).
- **The checkpoint** (`RT_JOB_CHECKPOINT`) is drafted on the UI thread by `rt_review_checkpoint_save`: each git
  repository's HEAD from its status, and a copy of each path the status names. The job lists the untracked folders,
  for at most 300 files a repository, and reads each file's text, skipping a file over 1 MB and any file that would
  take the total past `RT_CHECKPOINT_BYTES_MAX` (64 MB), and records a missing file as one that does not exist. A
  landed checkpoint replaces the last and restarts the review, which then shows the changes since it instead of since
  HEAD.
- **Document changes** (`RT_JOB_CHANGES`). `rt_changes_sync_document` follows the active buffer. It waits for
  a 200 ms pause between edits before requesting another comparison. The job compares a snapshot with HEAD
  (`git cat-file -p`) or, for an edited file outside Git, the saved text. A status refresh can update the baseline
  even when the buffer hasn't changed. The gutter and both diff layouts share the result. Switching layouts
  doesn't add a stop to Back or Forward.
- **Explicit comparisons** can use the file on disk or the review checkpoint. Git comparisons skip binary,
  UTF-16 and UTF-32 documents, and files over 2 MB, which are read in part: Rethinkify shows the file itself and says
  why. A deleted text file opens with an empty working side, without loading a document; the address box, the
  selected file and the status bar name it.

## History

- **History** (`RT_JOB_TIMELINE`) merges repository logs by commit time, showing 200 commits at first.
  The commits and changed files lists share their scrollbars with their right dividers, like the sidebar.
  Drag the three dots to resize a pane and the thumb below to scroll its list.
  Selecting a commit reads its changed paths; selecting a path reads a unified patch against the first parent
  or the empty tree for a root commit. One job runs at a time. A newer selection cancels the current read and
  replaces the pending one. The UI checks workspace and ticket generations before binding results.

## The run and agent mode

- **Start.** `rt_start` starts the jobs and the session's recent lists, gives the platform the text a crash report
  carries (which says reports are off for a self-test, and for an agent without network), and reads the command line.
  A `-tool:` call returns there, for libdesktop to serve. A console mode (`/test`, `/spell:`, `/projects`, `/index`,
  each also as `--`) goes to `rt_cli_run`, which runs it with no window and quits with its
  exit code. Otherwise `rt_start` reads the settings, opens the window (at its saved place, unless an agent runs it),
  and starts the flow on the path argument or the session's folder and document. It then starts the crash sender
  (`RT_JOB_CRASH`) unless an agent runs it, and the release check, which `rt_updates_startup` skips for an agent and
  a self-test.
- **Agent mode** is libdesktop's session ([apps](../../dd/docs/apps.md#agent-mode)); Rethinkify adds its tools in
  `rt_mcp_tool_table` and its commands' tiers in `rt_cmd_rows` ([mcp.md](mcp.md)). An agent's window is out of
  sight unless the session asks to see it, and what the session allows is kept in `agent.allow`.

## Where this lives

| Part | Where |
| --- | --- |
| The state | `rt_app.h`: `rt_app`, `rt_state`; `rt_app.c` |
| The run | `rt_main.c`: `rt_start`, `rt_stop`, `rt_on_job_done`, `rt_main_job_done_of`, `rt_on_timer` |
| Posting | `rt_ui_window.c`: `rt_ui_post`, `rt_ui_request_sync`, `rt_ui_sync`; `rt_seams.c`: `production_post` |
| Jobs | `rt_job.h`: `rt_job_kind`, `rt_ticket`, `rt_input`, `rt_job_run_input`, `rt_job_deliver`, `rt_job_take`; `rt_job.c`: `priority_of` |
| Memory | `rt_alloc.h`: `rt_alloc`, `rt_alloc_use`, `rt_pack`, `rt_block_free` |
| Documents | `rt_app.h`: `rt_docs_add`, `rt_docs_use`; `rt_flow.c`: `add_document`, `submit_load`, `load_work`, `superseded` |
| Reading and saving | `rt_doc.h`: `rt_doc_read`, `rt_doc_fill`, `rt_doc_save`; `rt_doc.c`: `write_document`; `rt_flow.c`: `do_save` |
| Load and reload | `rt_flow.c`: `rt_flow_job_done`, `reload_delta`; `rt_doc.h`: `rt_doc_set_reloaded_ranges` |
| Edits and format | `rt_edit.c`: `replace_in_buffer`, `rt_edit_format_done` |
| Spelling | `rt_doc.c`: `rt_doc_spell_checks`; `rt_edit.h`: the spell-check mode |
| Search | `rt_search.c`: `start_search`, `search_work`, `previous_keys`, `rt_search_job_done` |
| Languages | `rt_code.h`: `rt_code_language_of`, `rt_code_syntax_of`; `rt_cparse.c`; `rt_lang.c` |
| Indexes | `rt_index.h`: `rt_index_state`, `rt_index_input`; `rt_cparse.h`: `rt_cparse_request`; `rt_rindex.h` |
| Navigation | `rt_refs.h`: `rt_refs_find`; `rt_resolve.h`: `rt_resolve_definition_at_caret`, `rt_resolve_include` |
| Disk | `rt_disk.c`: `rt_disk_refresh`, `rt_disk_job_done`; `rt_flow.c`: `rt_flow_refresh_focused`, `verify_next` |
| Saving and empty text | `rt_flow.h`: `rt_flow_save_preflight`; `rt_doc.h`: `rt_doc_text_copy` |
| Shell timers | `rt_ui.h`: `rt_ui_timer_arm`, `rt_ui_timer_disarm`; `rt_app.h`: the `RT_ACT_SHELL_TIMER_*` ids |
| Files command target | `rt_tree.h`: `rt_tree_command_target`, `rt_tree_keep_selection` |
| History | `rt_history.c`: `rt_history_refresh`, `rt_history_job_done`; `rt_git.c`: `rt_git_timeline`, `rt_git_changed_files`, `rt_git_patch` |
| Workspace and git | `rt_workspace.h`: `rt_workspace_scan`, `rt_workspace_status`; `rt_workspace.c`: `start_status`; `rt_git.h`: the `rt_git_*_arguments` |
| Seams and processes | `rt_seams.h`: `rt_seams`, `rt_seams_set`; `rt_proc.h`: `rt_proc_run` |
| Review | `rt_review.h`: `rt_review_build`, `rt_review_checkpoint_save`, `rt_review_checkpoint`; `rt_reviewinputs.h`; `rt_changes.h` |
| Agent and console | `rt_mcp.c`: `rt_mcp_tool_table`; `rt_cmd.c`: `rt_cmd_rows`; `rt_cli.c`: `rt_cli_run` |
| Updates and crashes | `rt_updates.c`: `rt_updates_startup`, `rt_crash_start`; `rt_main.c`: `set_crash_text` |
