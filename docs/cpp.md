# Rethinkify — Polyglot Code Analysis, Compact CSR & Reverse Index

Go to Definition (`F12`), Find References (`Shift+F12`), Switch Header/Source (`Ctrl+F12`),
Go to Test (`Ctrl+Shift+F12`), Sticky Enclosing Scope, Symbol-Level Diff Outlines,
`#include`/import dependency graphs and trigram-accelerated workspace search all run on
Rethinkify's own in-process polyglot analysis engine: a table-driven C/C++ lexer (`cpp_lex`),
single-pass declaration & import parsers for **C/C++** (`cpp_index`) plus **Rust**, **C#**,
**TypeScript/JS** and **Python** (`lang_parsers`), a compact immutable CSR symbol store, a
compressed identifier & trigram reverse index (`reverse_index`), and a two-stage lexical
reference engine (`cpp_refs`). Nothing else is linked or run — no compiler front end,
language server, libclang, tree-sitter, or persistent disk index cache.
When an active CMake build directory contains `compile_commands.json`, Rethinkify extracts
its `-I`, `/I` and `-isystem` include paths so `F12` on `#include` opens external headers
directly and symbol lookups lazily index `#include`d external headers on demand.

## What it can and cannot do

Names resolve lexically with scope heuristics rather than full semantic type checking
([Where a name leads](#where-a-name-leads)):

- a local or a parameter leads to its declaration in the function; a member, through the type
  its object is declared with, to that class or a base; any other name to the declarations the
  file's includes reach, in the scopes it is written in, so an overload set is a ranked set of
  candidates;
- names reached through a template parameter (`T::`) or a base that depends on one, ADL,
  `using` declarations, `using namespace` and namespace aliases are not resolved, nor is a
  type `auto` takes from what the resolver does not follow - arithmetic, most overloaded
  operators, a lambda's result - and the standard library outside the workspace is not
  indexed;
- declarations synthesized solely by macro expansion have no symbol;
- gitignored build output, unopened lazy folders and files over 4 MB are skipped.

What that buys: code that does not compile, has not been configured or is half-typed still
indexes immediately; there is no background server to warm up; and indexing runs in a single
multi-core pass at hundreds of MB/s directly inside Rethinkify's own process.

## High-speed lexer (`cpp_lex`)

`cpp_lex` scans a flat UTF-8 buffer into slices with zero text copying:

- **256-byte character-class table** (`char_table`) for single-load identifier, digit and
  whitespace classification.
- **26-letter bucketed keyword lookup** (`keyword_buckets`) rejecting >90% of identifiers
  in two instructions without scanning the 92-keyword table.
- **O(1) punctuator switch** replacing linear multi-char operator probing on `;`, `(`, `)`,
  `{`, `}`, `,`.
- **SIMD `std::memchr` comment scanning** for `//` (with spliced-newline check) and
  `/* ... */` blocks.
- **Raw-byte `skip_brace_block()`**: ~85% of bytes in C/C++ codebases sit inside function
  bodies. `skip_brace_block` scans balanced `{ ... }` directly at raw byte speed (honouring
  comments, strings, raw strings `R"(...)"` and embedded `#` directives) while keeping exact
  0-based line numbers for declaration `end_line` spans and simultaneously emitting every
  non-keyword identifier token inside the body straight into the reverse index.

The lexer is deliberately separate from libdesktop's per-line syntax highlighter, whose
single 32-bit carry cookie keeps typing O(edited lines) without raw-string or splice state.

## Declaration & `#include` parser (`cpp_index`)

`cpp::parse_declarations` maintains a lightweight scope stack (`namespace`, `class`,
`struct`, `union`, `enum`) and emits every scope-level declaration in a single linear pass
while skipping function bodies via `skip_brace_block()`.

It indexes namespaces, classes, structs, unions, enums, enumerators, functions/methods,
variables, type aliases, concepts, macros and `#include "..."` / `#include <...>` directives,
recording both opening `line` and closing-brace `end_line` on each `cpp::symbol` (packed in
**28 bytes**, `<= 32` bytes per symbol).

### Real-world open-source C/C++ idioms handled

- **Export & visibility macros / attributes before tags**: `class JXL_EXPORT [[nodiscard]] Decoder final : public Base`, `struct __declspec(dllexport) alignas(64) CacheNode` — a bounded lookahead distinguishes export/attribute macros from C-style `struct Foo create() {}` function return types.
- **Out-of-line nested definitions**: `struct Outer::Inner { void nested_fn(); };` splits `Outer` into `scope` and `Inner` into `name` while ignoring `::` inside base clauses (`: public ui::frame_host`).
- **C `typedef struct` / `typedef enum` idioms**: `typedef struct { ... } AVSize;` indexes `AVSize` as a type alias; `typedef struct AVPacket { ... } AVPacket;` indexes `AVPacket` once without duplication.
- **Un-semicoloned macro calls**: statement-like macros (`HWY_BEFORE_NAMESPACE()`, `JXL_FIELDS_NAME(ColorEncoding)`, `UCLASS()`) automatically reset when a declaration-starting keyword (`namespace`, `class`, `struct`, `static`, `virtual`, `inline`, `constexpr`, `template`, `friend`, etc.) follows.
- **C++20 `requires`-expressions**: `template<class T> void f(T t) requires requires(T x) { x.foo(); } { ... }` skips the requires-expression block cleanly before matching the real function body.
- **Every `#if` / `#else` / `#elif` branch** is indexed; symbols in alternative branches are
  flagged (`symbol_flag::alternative_branch`) and ranked below primary-branch siblings.

### Enclosing scopes & symbol-level diff intersection

Because every braced declaration records `[line .. end_line]` in source order:

- `cpp::index::enclosing_symbols(file, line)` returns the outer-to-inner scope chain (e.g.
  `item_pointer_controller › open_item (line 104)`), powering the editor's **Sticky Scope**
  header and annotating every `Shift+F12` reference hit with its enclosing function.
- `cpp::index::changed_symbols(file, changed_lines)` intersects sorted git diff / live-reload
  line numbers with declaration ranges in O(symbols + log changed), listing the exact
  functions and types modified beneath each file in the **Changed Files** panel.

## Polyglot parsers (`lang_parsers`)

Alongside the C/C++ lexer and declaration parser, `lang_parsers.cpp` runs disk-speed
single-pass lexical parsers and comment/string-aware identifier scanners for:

- **Rust (`.rs`)**: `mod`, `struct`, `enum`, `trait`, `type`, `fn`, `const`, `static`,
  `macro_rules!`, `impl [Trait for] Type` scopes, `use`/`mod` imports, nested `/* /* */ */`
  block comments, raw strings `r#"..."#`, and lifetime `'a` vs char-literal distinction.
- **C# (`.cs`)**: block and file-scoped `namespace Foo.Bar;`, `class`, `struct`, `record`,
  `interface`, `enum`, `delegate`, methods, constructors, properties, `using` directives,
  verbatim `@"..."` / interpolated `$@"..."` / raw `"""..."""` strings, and brace-tracked
  `end_line` spans.
- **TypeScript / JavaScript (`.ts`, `.tsx`, `.js`, `.jsx`, `.mjs`, `.cjs`)**: `class`,
  `interface`, `type`, `enum`, `namespace`, `function`, arrow/const bindings, methods,
  `import ... from` / `require(...)` edges, template literals, and regex safety.
- **Python (`.py`, `.pyw`)**: `class`, `def`, `async def`, indentation-based scope nesting
  and `end_line` spans, `import` / `from ... import`, and triple-quoted strings.

`F12` and `Shift+F12` rank candidates by **same language** and **same repository** first so
polyglot workspaces keep Rust, C#, C++, TypeScript and Python lookups isolated and exact.

## Where a name leads

`cpp_resolve` (`cpp::resolver`) says where a name at a place in a C or C++ file leads. It reads
the index and the text around the name - no type checker, but the scopes and the types the
code writes down:

- **Locals and parameters**: the enclosing function is scanned block by block for what it
  declares - parameters, a lambda's, `catch`, the conditions of `for`, `if`, `while` and
  `switch`, structured bindings and statements - so a name leads to the declaration in scope
  where it is used, an inner one hiding an outer. `a < b > c` and `a && b(c)` are not taken
  for declarations.
- **Members**: the type of what a member is reached through comes from its declaration - a
  local, a parameter, a member or a global - through aliases, smart pointers, `auto` from a
  call, a cast or `make_unique`, `*p`, `std::move`, `?:`, the elements of a container or a
  class's `operator[]`, structured bindings over maps and pairs, and member templates
  (`as<T>()`). The member is looked up in that class and its bases, a template base given the
  arguments written for it (CRTP). A type the workspace does not declare - the standard
  library's - leads nowhere rather than to a guess.
- **Other names** lead to declarations the file can see: what its `#include`s reach,
  transitively, looked up in the namespaces and classes the name is written in, then outward;
  `ns::name` and `::name` from where they are qualified. `std` is always the global `std`.
- **Ranking**: a call's count of arguments chooses among overloads. From a use the definition
  comes first, and from a declaration its other half, in the same scope. Then the same file,
  then the nearer folder. A definition in another platform's folder (`posix/`, `linux/`,
  `mac/` on Windows; `win/` elsewhere) comes after this platform's, and an `#if` alternative
  after the primary branch.

When nothing the file can see declares a name, its declarations elsewhere in the repository
are offered as a guess, which the status bar says. A member of a type not known is guessed from
the classes the file can see; a name that could be several unrelated things is no link, though
`F12` still offers each. Rust, C#, TypeScript and Python names resolve by name alone, ranked by
language and repository. An answer takes a fraction of a millisecond, so it is asked again as
the pointer moves.

## Compact zero-disk-cache memory architecture

Rethinkify avoids a persistent disk index cache entirely — instead it rebuilds from disk at
130–220 MB/s and packs the live index into flat, cache-friendly structures with minimal RAM:

- **Contiguous string arena (`cpp::name_table`)**: one flat `std::string` blob + 4-byte
  offsets + open-addressed `uint32_t` slot table (zero per-string heap allocations; ~5×
  smaller than `std::unordered_map<std::string, ...>`).
- **Immutable CSR symbol snapshot (`cpp::frozen_data`)**: one flat `symbols` array sorted
  by `(file, line)`, 4-byte `file_offsets`, and 4-byte `name_offsets` + `name_indices` CSR
  built in two O(N) counting-sort passes (zero duplicate `symbol` structs). Live edits on
  open files write into a tiny bit-31-tagged mutable overlay (`overlay_bit = 0x80000000u`),
  leaving the frozen snapshot strictly immutable and lock-free.
- **Zero-copy `#` symbol catalog**: `quick_open::symbol_catalog` reads `frozen_data`
  directly (0.00 ms build, 0 bytes copied) and fuzzy-scores each distinct symbol name once
  via the CSR table.
- **Parallel flat-array reverse index (`idx::reverse_index`)**: inspired by Diffractor's
  compressed posting lists (`model_postings.h`), built in the **same single pass** as
  declaration parsing via a balanced 64-bucket parallel MSB radix sort with exact bucket
  pre-counting (zero bucket reallocations):
  1. **Exact Identifier Postings** (`uint64_t` FNV-1a hash → delta-varint `file_id` list):
     **12 bytes/term** (`_ident_keys` + `_ident_offsets`) plus compressed VByte postings in
     `_arena`. `Shift+F12` (`find_references_fast`) reads only the matching files + open
     buffers in **O(hits)** time (~1 ms even across 34,554 sources).
  2. **Case-Folded 24-Bit Trigram Postings** (`uint32_t` trigram → delta-varint `file_id`
     list): **10 bytes/term** (`_trigram_keys` + `_trigram_offsets` + `uint16_t` counts)
     pruning non-matching files off the UI thread in **< 0.25 ms** before `Ctrl+Shift+F`.
  3. **Zero duplicate path strings**: `contains_file()` binary-searches a 4-byte sorted index
     over `files` instead of maintaining a separate string hash set.

## Parallel multi-core indexing & real-world benchmarks

`cpp::index::build_parallel` claims small batches of files across up to 12 worker threads,
opening each with `platform::file_open_mode::sequential_scan` into one reusable flat buffer
per thread (zero per-line `std::string` allocations, parallelising Windows NTFS `CreateFileW`
opens alongside lexing and reverse-index token extraction). Multi-repo workspaces walk
repositories in parallel, skip build/package artifact directories (`node_modules`, `target`,
`obj`, `.venv`, `.corext`, `.NET bin/`), and cap mega-workspaces (> 20 repos) via BFS with
on-demand lazy subtrees and active-repo git status.

Measured with Release `rethinkify-64.exe /index:<folder>` on Windows x64 (full declarations +
import graph + CSR + VByte reverse index + zero-copy `#` catalog + Explore model):

| Codebase | Files (Sources) | Source MB | Declarations | Total index | IO + Parse | Working Set | `Shift+F12` | Trigram narrow |
|---|---:|---:|---:|---:|---:|---:|---:|---:|
| **m365-rust-libs** (Rust + C#) | 631 (298) | 3.6 MB | 6,309 | **31 ms** | 18 ms (200 MB/s) | **19 MB** | 0.64 ms | 0.018 ms |
| **apps workspace** (17 C/C++ repos) | 3,158 (2,104) | 39.8 MB | 135,906 | **476 ms** | 308 ms (129 MB/s) | **61 MB** | 8.25 ms (253 hits) | 0.029 ms |
| **PlatformClients** (C# + Rust) | 4,297 (3,647) | 31.6 MB | 44,372 | **339 ms** | 249 ms (127 MB/s) | **55 MB** | 1.27 ms | 0.033 ms |
| **FFmpeg** (C) | 11,463 (4,852) | 69.6 MB | 131,041 | **553 ms** | 328 ms (212 MB/s) | **98 MB** | 10.5 ms | 0.064 ms |
| **libaom** (C/C++) | 1,519 (1,292) | 32.5 MB | 59,402 | **242 ms** | 176 ms (185 MB/s) | — | 2.4 ms | 0.030 ms |
| **`C:\code`** (57 polyglot repos) | 62,412 (34,554) | **488.8 MB** | **1,286,884** | **4.23 s** | 2.70 s (181 MB/s) | **204 MB** | **1.00 ms** | 0.213 ms |

## Navigation commands

- **`F12` — Go to Definition (or `#include`)**: where the name at the caret leads
  ([Where a name leads](#where-a-name-leads)), or the file an `#include` names (including
  external headers via `compile_commands.json`). Pressing `F12` repeatedly at the destination
  cycles the ranked candidates without a popup.
- **A click on a link, navigating**: the same resolution, to the most relevant place - a use to
  its definition, a definition to its declaration and back, a name declared once to its
  references ([design.md](design.md#navigation)). The status bar says where a link leads while
  the pointer rests on it.
- **`Shift+F12` — Find References**: uses the identifier reverse index + parallel lexical
  scanner (skipping comments and strings), grouping results by file ranked by active file and
  repository and prefixing each match with `[enclosing_symbol]`.
- **`Ctrl+F12` — Switch Header/Source**: jumps between matching header and source files,
  preferring the same folder.
- **`Ctrl+Shift+F12` — Go to Test**: switches between an implementation file and its
  corresponding test file (`foo.cpp` ↔ `test_foo.cpp` / `foo_tests.cpp` / `tests_cpp.cpp`).
- **`Alt+Left` / `Alt+Right` — Back / Forward**: walks up to 64 places - every file, finding and result
  the sidebar chose, every jump a link or a command made, and Explore as it was left - skipping
  deleted files and clamping out-of-range positions ([design.md](design.md#navigation)).

## Tests

`tests_cpp.cpp` tests the lexer, declaration parser (including `end_line`, `#include`,
real-world OSS idioms and indexing this repository), where a name leads, compressed reverse
index, lexical references, test-counterpart lookup, read-only git history parsing, and
large-scale Explore treemap culling. Run with `.\dd.ps1 test -L unit`.
