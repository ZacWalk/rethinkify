# Reviewing a change

To look through what an agent changed, step through the changes with the arrows in the title bar. The Review queue is for
keeping track of what you have read, or sending notes back.

The queue lists the files changed since a baseline, and shows what changed in each. The baseline is HEAD, or the
checkpoint where one is set. It makes no judgement of the code. How it is built, and how much it reads, is in
[design.md](design.md#review-checkpoint-and-changes).

## The queue

Open it from the side panel or from View. Its first line says how many files are left, and its rows are in two groups:

- **To review**: every changed file you have not marked.
- **Reviewed**: the files you have marked. The group starts folded. A mark lasts until the file's text changes from the
  text it marked.

A row shows the file's name, the lines added after `+` and the lines removed after `−`. Selecting one shows its
changes.

| To | Use |
| --- | --- |
| Mark the file shown and go to the next one | Review > Mark Reviewed and Next |
| Step through the changes, from one file on to the next | The title bar's arrows, or `Alt+F5` and `Shift+Alt+F5` |
| Step through the changed files | `Alt+F6` and `Shift+Alt+F6` |
| Attach a note to a line of a saved file | Review > Add Note (`Ctrl+Shift+N`) |
| Copy the notes, each with its line, as a prompt for an agent | Review > Copy as Prompt |

## The checkpoint

Review > Set Checkpoint makes the workspace as it stands the baseline, so the queue shows only what changes from there.
That separates one turn of an agent's work from the next. Clear Checkpoint goes back to HEAD.

Marks, notes and the checkpoint last until Rethinkify closes. Nothing is written to disk or to git.

## Limits

- A file over 1 MB, or one with a NUL byte in its first 8000 bytes, is listed as binary, with no line counts.
- The queue reads at most 400 changed files.

## Where this lives

- `src/rt_review.c`: the job, the marks, the notes, the prompt and the checkpoint.
- `src/rt_reviewinputs.c`, `src/rt_review_model.c`: the texts it reads, and the model it builds from them.
- `src/rt_queue.c`: the queue. `src/rt_menu.c` and `src/rt_cmd.c`: the Review menu and its commands.
- `tests/review_tests.c`, `tests/reviewinputs_tests.c`: their tests.
