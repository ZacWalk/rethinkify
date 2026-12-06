# What the review looks for

When an agent writes the code, the reader's job is to find what needs eyes in a change too large to read line by
line. Rethinkify reads each change against its baseline - the checkpoint, or HEAD before one is set - and flags what
studies of AI-written code keep finding: complexity added faster than it is removed, code copied rather than reused,
tests bent until they pass, errors swallowed, and dependencies that do not exist. Every signal is lexical, worked out
from the texts before and after with no compiler (`review_signals.cpp`): a finding is a reason to look, not a verdict.

A file with a **warning** or a **caution** needs eyes, and its findings are listed beneath it in the Review queue; a
file with only **info** is for a skim, its findings in its changes. A finding chosen shows on a row over its line, in
the editor or the changes, what was found and why it matters - `Needs eyes` for a warning, `Worth a look` for a
caution, `Note` for info - the reason in a few words from `review::why`, which the tables below give at length.

## Functions

| Signal | Level | Flags |
|---|---|---|
| `complexity_up` | caution; warning past twice the limit | a function's Cognitive Complexity rose by 5 or more |
| `complex_function` | caution; warning past twice the limit | a function the change wrote, or nudged past the limit, is over 15 |
| `long_function` | caution | a function over 80 lines, new or grown by 20 |
| `deep_nesting` | caution | control flow nested 4 deep, deeper than before |
| `hollowed_body` | warning | a function of 6 lines or more cut to a stub |
| `stub_added` | warning | `not implemented`, `todo!()`, `unimplemented!()`, `NotImplementedException` and the like |
| `large_change` | info | a file changed by more than 400 lines |

Why: studies of assistant-written code report complexity and static-analysis warnings rising after adoption, and a
hollowed body or a stub is how an agent makes a hard part compile without doing it. A body that was already empty, or
whose work moved into its constructor's initializer list, is not hollowed; "placeholder" and "for now" count only as a
stub says them - a placeholder implementation, for now just return - not as a placeholder jump or room for now.

## Tests

| Signal | Level | Flags |
|---|---|---|
| `test_deleted` | warning | a test file deleted with tests or assertions in it |
| `assertions_removed` | warning | a test with fewer assertions than before, or tests removed |
| `test_skipped` | warning | a test skipped, ignored or disabled |
| `test_special_case` | warning | code that asks whether it runs under test |
| `matcher_loosened` | caution | an exact assertion turned loose: equality to truthiness, a tighter matcher to a looser one |
| `expectation_edited` | caution | an assertion's expected value changed, rather than the code under it |
| `assertion_free_test` | caution | a new test that asserts nothing |
| `mock_heavy_test` | caution | a test that mostly mocks what it tests |
| `untested_change` | info | a changed function no test file names |

Why: an agent told to make the tests pass can pass them by changing the tests; benchmarks built to catch it find
models editing, skipping and special-casing tests. The tests are where a reviewer's trust comes from, so a weakened
test outranks most other findings.

Tests that moved are not lost: where the change adds most of the removed assertion lines to another test file, or a
test file elsewhere in the folder names most of the removed tests - as when tests follow their code into a library -
the finding is `code_moved` instead. An assertion is a `should::`, `assert`, `check`, `expect` or `verify` call, or a
macro with CHECK, ASSERT, EXPECT, REQUIRE or VERIFY among its words (`IW_CHECK_EQ`, `BOOST_REQUIRE`); a test is a
test framework's macro or a project's own `*_TEST`, and failing those a function of a test file.

## Errors, secrets and shortcuts

| Signal | Level | Flags |
|---|---|---|
| `error_swallowed` | warning | an empty `catch`, `except: pass`, `let _ = ...` on a `Result`, a promise rejection ignored |
| `secret_added` | warning | what looks like a key, a token or a password, masked in the finding |
| `suppression_added` | caution | `NOLINT`, `#pragma warning(disable)`, `eslint-disable`, `# type: ignore` and the like |
| `todo_added` | info | a new TODO, FIXME or HACK |
| `hardcoded_value` | info | a URL, an IP address or a path written into code |

Why: reviews of AI-authored pull requests report error handling and security as the most common gaps, and a
suppression or a swallowed error turns a visible problem into an invisible one. A marker the same edit removed is not
reported as added, and an empty `catch` whose comment gives a reason - five words or more, not `// ignore` - is a
decision rather than an oversight.

## Copies, includes and names

| Signal | Level | Flags |
|---|---|---|
| `import_unresolved` | caution | an `#include` or import that resolves to no file in the folder |
| `code_copied` | caution | six lines or more that already exist elsewhere in the folder, found through the trigram index |
| `code_moved` | info | a block that left one file and arrived in another |
| `narration_comments` | info | comments that say what the next line does |
| `naming_drift` | info | new names in another case than the file's own |

Why: assistants write a new copy of what already exists, where a person would have found and reused it; analyses of
large commit histories report duplicated blocks rising and moved, reused code falling as assistants spread.

## Dependencies

A manifest's new dependencies - `Cargo.toml`, `package.json`, `*.csproj`, `Directory.Packages.props`,
`packages.config`, `requirements*.txt`, `pyproject.toml`, `vcpkg.json`, CMake's `FetchContent`, dd's
`dd-dependencies.json` - are findings of their own (`dependency_added`, info). With Review ▸ Check New Dependencies
Online on, each one's registry - crates.io, npm, PyPI, NuGet - is asked once a session; `dependency_unverified` is a
warning where the package does not exist or was first published in the last 30 days, and a caution where it has under
a thousand downloads.

Why: models recommend packages that do not exist, and a name hallucinated often enough is one an attacker can
register. Nothing is asked of a registry until the user turns the check on.

## The trends

Explore's Trends lens reads the same signals across history, week by week: complexity added and removed, functions
left complex or long, duplicate blocks added, test assertions added and removed, and lines rewritten within 21 days of
being written. A codebase drifting shows as bars that keep growing.

## The audit

`rethinkify-64.exe /audit[:<folder>]` runs the review over each repository's recent commits, each against its first
parent, and prints what it finds: the findings by kind, every warning but complexity's commit by commit, the most
complex functions the commits wrote, and a few cautions of each kind. `/audit-json` prints a line of JSON a finding
instead; `/commits:<n>` (30) and `/since:<date>` choose the commits. It is how a team sees what its agents' commits
carried, and how the signals are judged on code that was really written. A root commit, an import with no parent, is
passed over, and so is `import_unresolved`: a sibling library's headers then are not its headers now.

## Generated and vendored code

A file under `generated/`, `vendor/`, `third_party/`, `external/`, `node_modules/` or a hidden tool folder (`.dd`,
`.yarn`; `.github` is the project's), or whose first lines say a tool wrote it (`@generated`, `DO NOT EDIT`), is counted
in the change but not reviewed, and Explore leaves it out of the health figures. A header's `detail/` or `impl/`
part, which it includes at its end and which includes it back, is one unit with it, not a dependency cycle.

## Limits

- At most 400 files and 1 MB a file are read for one review; a larger file is listed, not analysed.
- Languages: C and C++, Rust, C#, TypeScript and JavaScript, Python. Test checks run on files whose name or folder
  says they are tests.
- Lexical, not semantic: a regex literal or a nested template literal can be misread for the rest of its line, and an
  include of a generated header reads as unresolved.
- The limits - complexity 15, a rise of 5, 80 lines, nesting 4, 400 lines changed - are `review::limits`.
