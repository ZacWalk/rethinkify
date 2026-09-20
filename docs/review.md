# What the review looks for

When an agent writes the code, the reader's job is to find what needs eyes in a change too large to read line by
line. Rethinkify reads each changed file against its baseline - the checkpoint, or HEAD where none is set - and flags
complexity added, code copied rather than reused, tests weakened, errors swallowed, secrets written in, and
dependencies that may not exist. Every signal is lexical, worked out from the two texts with no compiler: a finding is
a reason to look, not a verdict. How the review runs, and how much it reads, is in
[design.md](design.md#review-checkpoint-and-changes).

## Levels and the queue

A finding is a **warning**, a **caution** or **info** (`rt_signal_level`). The Review queue sorts the changed files
into three groups:

- **Needs eyes**: a file with a warning or a caution.
- **Skim**: any other changed file.
- **Reviewed**: a file marked reviewed. The group starts folded, and a mark lasts only until the file's text changes
  from the text it marked.

A row shows the file's name and a badge: the lines added after `+`, the lines removed after `−`, then the warnings
after `W` and the cautions after `C`. The queue lists files, not findings. In the code view a finding's line has a dot
in the gutter, in its level's colour, and a mark on the minimap; pressing the dot opens rows over the line that say
what the check found and why it matters, headed `Needs eyes`, `Worth a look` or `Note` by level
(`rt_signal_message_line`).

The queue's context menu toggles a file's mark. Review > Mark Reviewed and Next marks the file shown - the one Changes
shows against the baseline, else the queue's selected row while the queue shows, else the one in the editor - and goes
to the first file still to review, under Needs eyes and then Skim; when none is left the status line says so. Review >
Next Finding (F8) and Previous Finding (Shift+F8) step through the warnings and cautions of the files not marked
reviewed, in the queue's order, one stop per line, and the status line says which stop of how many it is. Git > Next
Changed File (Alt+F6) and Previous Changed File (Shift+Alt+F6) step through the changed files in the queue's order,
showing each file's changes, or the file itself where its changes cannot be shown. Review > Add Note (Ctrl+Shift+N)
attaches a note to a line of a saved file, and Review > Copy as Prompt puts a prompt for the agent on the clipboard:
the notes, each with its line, then at most 60 warnings and cautions, warnings first, from the files not marked
reviewed.

## Functions

| Signal | Level | Flags |
| --- | --- | --- |
| `complexity_up` | caution; warning over 30 | a function whose complexity rose by 5 or more |
| `complex_function` | caution; warning over 30 | a function over 15 that is new, or rose by 1 to 4 |
| `long_function` | caution | a function over 80 lines that is new, or grew by 20 lines or more |
| `deep_nesting` | caution | a function nested 4 deep or more, and deeper than in the baseline |
| `hollowed_body` | warning | a body of 6 lines or more cut to a stub of 3 lines or fewer |
| `stub_added` | warning | in a program file that is not a test: `todo!(`, `unimplemented!(`, `NotImplementedError`, `NotImplementedException`, or a stub's phrase in a comment or a string |
| `large_change` | info | a file, not vendored, with more than 400 lines added and removed |

The first five need a function's bounds, so they run on the languages Rethinkify parses (`rt_code_language_of`): C
and C++, with Objective-C's `.m` and `.mm` and CUDA's `.cu`; Rust; C#; TypeScript and JavaScript; and Python.
Complexity is Cognitive Complexity. A body whose baseline is a stub already is not hollowed, and nor is a constructor
whose initializer list grew.

A stub's phrases are such as `not implemented`, `unimplemented`, `stub implementation`, `in a real implementation` and
`code goes here`, as whole words in a comment or a string (`sig_stub_phrase`). `placeholder` counts before a noun such
as `implementation` or `value`, after `is a` or `just a`, or alone; `for now` counts first in its comment or string,
or beside a shortcut such as `just`, `return` or `hardcoded`. Doc comments (`///`, `//!`, `/**`) are not read for
phrases, and nor are the strings on a line holding `501`.

Why: a stub or a hollowed body makes a hard part compile without doing it, and complexity added a function at a time
is what makes code hard to change.

## Tests

| Signal | Level | Flags |
| --- | --- | --- |
| `test_deleted` | warning | a deleted test file that held tests or assertions |
| `assertions_removed` | warning | a test left with fewer assertions, or tests removed holding more assertions than the change added |
| `test_skipped` | warning; caution with a reason | a test skipped, ignored or disabled: `DISABLED_`, `GTEST_SKIP`, `#[ignore`, `[Ignore`, `it.skip`, `xit(`, `@pytest.mark.skip`, `@unittest.skip` and the like |
| `test_special_case` | warning | in a program file that is not a test: a comparison with a `"test_..."` string, or a phrase such as `make the test pass` |
| `matcher_loosened` | caution | fewer strict matchers and more loose ones: `toEqual` to `toBeTruthy`, `assertEqual` to `assertTrue`, `EXPECT_EQ` to `EXPECT_TRUE` and the like |
| `expectation_edited` | caution | an assertion that kept its shape but changed a literal |
| `assertion_free_test` | caution | a new or changed test that asserts nothing and is not skipped |
| `mock_heavy_test` | caution | a test with 3 mocks or more and at most 1 assertion |
| `untested_change` | info | a changed function that no test file names |

The test checks run on test files of the parsed languages. A test file's name holds `test`, `_spec.` or `.spec.`, in
any case, or its path has a `test` or `tests` folder (`rev_is_test_path`). A skip is a caution, not a warning, where
its line holds `reason`, or where a Rust `#[ignore` or a C# `Skip` gives a quoted one.

In C and C++ an assertion is a call of `assert`, `check`, `expect` or `verify`, of a name starting `assert_` or
`check_`, or of a `should::` function, or an all-capitals macro with `CHECK`, `ASSERT`, `EXPECT`, `REQUIRE` or `VERIFY`
among its words, but `EXPECT_CALL`. A test is a framework's macro - `TEST`, `TEST_F`, `TEST_P`, `TYPED_TEST`,
`TEST_CASE`, `SCENARIO`, `BOOST_AUTO_TEST_CASE` and the like - or a project's own `*_TEST` or `*_TEST_CASE`; in a test
file with none, each function is a test.

`untested_change` runs in the live review alone, and only with the index and the reverse index built: of each file's
changed functions, most complex first, it reports at most 5 that no test file names, from the first 20 it asks about,
and passes over names too general to search for, such as `main`, `init` or `get`.

Tests that moved are not lost. Where the change adds at least 60% of a file's removed assertion lines to another test
file, or a test file elsewhere names at least 60% of the tests a file lost (the first 20 asked), its `test_deleted`
and `assertions_removed` become one `code_moved`.

Why: a change can make failing tests pass by changing the tests, and the tests are where a reader's trust in the rest
comes from, so a weakened test outranks most other findings.

## Errors, secrets and shortcuts

| Signal | Level | Flags |
| --- | --- | --- |
| `error_swallowed` | warning; caution in Rust | an empty `catch {}`; Python's bare `except`, `except Exception` or `except BaseException` holding only `pass` or `...`; Rust's `let _ =` on a call; JavaScript's `.catch(noop)`, `.catch(() => {})`, `.catch(null)` or `.catch(function(){})` |
| `secret_added` | warning | an AWS access key, a GitHub, Slack or Google token, a private key, a JSON Web Token, or a quoted value given to a name such as `password`, `secret`, `api_key`, `token` or `access_key` |
| `suppression_added` | caution | in a program file: `NOLINT`, `@ts-ignore`, `eslint-disable`, `type: ignore`, `noqa`, `NOSONAR` and the like; a `#pragma` that disables a warning; C#'s `SuppressMessage` and `unsafe`; Rust's `#[allow(`, an `unsafe` with no comment on safety, and `.unwrap()` outside tests; TypeScript's `as any` |
| `todo_added` | info | `TODO`, `FIXME`, `XXX` or `HACK` as a word in a comment |
| `hardcoded_value` | info | in a program file that is not a test: a URL, an IP address, or a path from a drive letter, `/home/`, `/Users/` or `/tmp/` |

A marker the same edit removed is not reported as added (`sig_new_markers`). An empty block whose comment gives a
reason of 5 words or more is a decision, not an oversight. A Rust `unsafe` is explained by a comment that mentions
safety on its line or in the 8 lines before.

A secret is masked in its finding but for its first 4 characters. A data file's unquoted `name = value` line counts
too, `export` or not; a test file and vendored code are checked for the token forms alone. A URL to `localhost`,
`127.0.0.1`, `0.0.0.0`, an `example.com`, `.org` or `.net` host, or a schema's host such as `w3.org` or
`json-schema.org` is not hard-coded, and nor is an IP address in `127.*` or `0.0.0.0`.

Why: a suppression or a swallowed error turns a visible problem into an invisible one, and a secret in a commit is
out of its author's hands.

## Copies, includes and names

| Signal | Level | Flags |
| --- | --- | --- |
| `code_copied` | caution | 6 lines or more, added, that exist elsewhere in the folder |
| `import_unresolved` | caution | an added `#include "..."`, relative import or `from .x import` that resolves to no file |
| `code_moved` | info | 6 lines or more removed in one place and added in another, in order, or tests that moved |
| `narration_comments` | info | added comments that narrate the code |
| `naming_drift` | info | new functions named in another style than the file's |

A line counts toward a copy or a move when it is code of 12 characters or more, with a letter or a digit, and not an
import. `code_copied` runs in the live review alone, with the index and the reverse index built, on files of the
parsed languages that are neither tests nor vendored: it asks the reverse index which files hold a block
(`files_containing`), at most 200 times a review, and compares at most 16 of the files it names.

`import_unresolved` reads the added lines of files in C and C++, TypeScript and JavaScript, and Python that are not
vendored. A quoted `#include` is looked for beside the file, then in each folder above it and in those folders'
`include` and `src`. A relative import or `require(` (`./`, `../`) is tried as written, with each extension, and as
the folder's `index`; a `.js` import is also tried as `.ts`. Python's `from .x import` is tried as a module or a
package beside the file, a folder further up for each dot after the first.

`narration_comments` reads the comments a program file adds, past its leading comment and leaving out doc comments.
It fires where 3 or more narrate - they open with a step such as `first,`, `next,` or `finally,`, or with `here we`,
`this function`, `we ` or `step N`, end with a single `!`, or hold an emoji - or where 6 lines of comment or more
make up at least 40% of the comment and code lines added. `naming_drift` compares the style of new functions'
names - `snake_case`, `camelCase` or `PascalCase` - with the baseline's, where the baseline names 5 functions or more
and 70% or more of them share one style.

Why: an agent writes a new copy of what already exists, where a person would have found it and reused it, and an
include it guessed reads as fine until the build.

## Which files get which checks

`rt_sig_kind_of` sorts a file by its name into a language, a comment dialect, and a program or data:

- **The parsed languages** get every check.
- **Other program files** get the line checks - `test_special_case`, `error_swallowed`, `suppression_added`,
  `stub_added`, `todo_added`, `secret_added` and `hardcoded_value` - and `narration_comments`, but no function, test,
  naming or copy check. Go, Java, Kotlin, Swift, Scala, Dart, Groovy, PHP, Zig and the shader languages HLSL and
  GLSL are read with C's comments; shell, PowerShell (with `.psd1`), Ruby and Perl with `#` comments; and the other
  code files, such as `.bat`, `.cmd`, `.asm` and the `.tpp` and `.ipp` headers, with none.
- **Data files** get `todo_added`, `secret_added` and `error_swallowed` alone. CSS, SCSS, Less, Protocol Buffers,
  JSONC and JSON5 are read with C's comments; YAML, TOML, INI, `.conf`, `.cfg`, `.properties`, CMake, make,
  Terraform, Nix, Docker, `.env` and the git and editor configuration files with `#` comments; any other file, such
  as Markdown, JSON or XML, with none.
- A file whose text is unchanged gets no check, a deleted file no line check, and a vendored file only the token
  forms of `secret_added`.

## Dependencies

A manifest's new dependencies are findings of their own (`dependency_added`, info). The manifests are `Cargo.toml`,
`package.json`, `*.csproj`, `*.fsproj`, `Directory.Packages.props`, `packages.config`, `requirements*.txt`,
`pyproject.toml`, `vcpkg.json`, CMake's `FetchContent_Declare` and `ExternalProject_Add` in `CMakeLists.txt` and
`*.cmake`, and dd's `dd-dependencies.json` (`rt_deps_is_manifest`).

With Review > Check New Dependencies Online on - it is off by default, and kept as `Review/CheckDependenciesOnline` -
each new package's registry is asked once a session: crates.io, npm, PyPI or NuGet (`rt_deps_check`). vcpkg, CMake
and dd dependencies are reported, never checked. `dependency_unverified` is a warning where the registry does not list
the package or first published it less than 30 days before, and a caution where it has fewer than 1000 downloads. A
registry answer of 200 that is not a JSON package record (a captive portal's or a proxy's HTML page, say) is no answer:
the package is neither found nor listed as missing, and no finding is made from it.

Why: a model can name a package that does not exist, and a name invented often enough is one an attacker can
register. Nothing is asked of a registry until the check is turned on.

## The trends

Explore's Trends tab reads the same measures across git's history, week by week (`rt_trends_build`): complexity
added and removed, functions left complex or long, duplicate blocks added, assertions added and removed, and lines
removed within 21 days of being added. A duplicate block is a repeated 4-line window, leaving out short, brace,
comment, include and import lines. The texts are read through one `git cat-file --batch`.

## The audit

`rethinkify-64.exe /audit[:<folder>]` runs the review over each repository's recent commits and prints a Markdown
report; `/audit-json[:<folder>]` prints a line of JSON a finding instead. `/commits:<n>` (30 by default) and
`/since:<date>` choose each repository's commits, and each switch may also start with `--`. A commit is read against
its first parent, and a root commit is passed over. Of each commit the audit reads at most 40 files, each in a
parsed language or a dependency manifest, at most 512 KiB a side (`rt_audit_default_limits`).

The report gives the repositories, commits and file changes read and the time taken; a table of the findings by kind
and level, with the commits they came from; every warning but complexity's, at most 400; the most complex functions
the commits wrote, at most 30; and at most 8 cautions of each kind, each repository's first before any second. A line
of JSON gives the repository, commit, day, author, subject, path, 1-based line, kind, severity, symbol, message and
evidence.

The audit has no index and asks nothing of the files on disk, so it finds no `code_copied`, `import_unresolved` or
`untested_change`. To tell a moved test from a lost one, it reads the folder's test files once, as `git ls-files`
lists them.

## Generated and vendored code

A file is vendored or generated where its path has a folder named `generated`, `vendor`, `vendors`, `third_party`,
`third-party`, `thirdparty`, `3rdparty`, `external`, `externals`, `extern`, `node_modules` or `wtl`, or a hidden
folder other than `.github`, or where its name ends `.g.cs`, `.designer.cs`, `_rtcd.h`, `.pb.h`, `.pb.cc`,
`_pb2.py`, `.min.js` or `.generated.h` (`rt_code_is_generated_or_vendored`). The review also counts a file whose
first 6 lines say, in any case, `@generated`, `do not edit`, `auto-generated`, `autogenerated`,
`automatically generated` or `generated file` (`rt_signals_looks_generated`). Such a file is counted in the change and
checked only for the token forms of secrets. Explore uses the path rule alone, and leaves such files out of its
health figures, its hotspots and its scan for duplicates.

A header's implementation part - in a `detail`, `details`, `impl`, `internal` or `inl` folder, or with an ending such
as `-inl.h`, `_impl.h`, `.inl`, `.ipp` or `.tpp` - is one unit with its header where the two include each other, not
a dependency cycle (`rt_code_is_implementation_part`).

## Limits

- A text larger than the review reads, or one with a NUL byte in its first 8000 bytes, is listed as binary and not
  analysed (`rev_is_binary`).
- The limits are `rt_signal_default_limits()`: complexity 15, a rise of 5, 80 lines, nesting 4 and 400 lines changed.
- The signals are lexical, not semantic: a quote inside a regular expression literal reads as a string, and a
  template literal nested inside another's `${...}` can be misread to the end of its line.
- A test file is known by its name alone, so `latest.c` is one.
- An include found only through a build's include folders, or a header a build generates, reads as unresolved.

## Where this lives

- `src/rt_signals.h`, `src/rt_signals.c`: the kinds and levels, the limits (`rt_signal_default_limits`), the reasons
  (`rt_signal_why`, `rt_signal_message_line`), and a file's and a change's analysis (`rt_signals_analyse_file`,
  `rt_signals_analyse_change`).
- `src/rt_sig_scan.c`: the lexical scan, and a file's language, dialect and kind (`rt_sig_kind_of`).
- `src/rt_sig_checks.c`: a file's checks (`rt_sig_file_checks`): functions, tests, lines and narration.
- `src/rt_sig_clone.c`: the checks across a change (`rt_sig_change_wide`): copies, moves, untested changes and
  unresolved includes.
- `src/rt_review.c`, `src/rt_review_model.c`, `src/rt_reviewinputs.c`: the live review, its model, its marks, notes
  and prompt, and its inputs.
- `src/rt_queue.c`: the Review queue. `src/rt_menu.c` and `src/rt_cmd.c`: the Review menu and its commands.
- `src/rt_deps.c`: the manifests and the registries. `src/rt_trends.c`: the trends.
- `src/rt_audit.c`, `src/rt_cli.c`: the audit and its command line.
- `src/rt_code.c`: the languages, and the rules for generated, vendored and implementation files.
- `tests/signals_tests.c`, `tests/review_tests.c`, `tests/reviewinputs_tests.c`, `tests/deps_tests.c`,
  `tests/trends_tests.c`, `tests/audit_tests.c`: their tests.
