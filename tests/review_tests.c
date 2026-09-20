// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Owner: WP9. The review's headless cases: notes and the prompt, the packed model, the checkpoint's readers and its
// job, the keys and test paths the review matches by, and the queue's steps through the files and their findings. The
// checkpoint's job runs on the job scheduler, with git and the window's mailbox faked.

#include "rt_review_model.h"

#include "rt_test_support.h"

#include "rt_app.h"
#include "rt_job.h"
#include "rt_path.h"
#include "rt_proc.h"
#include "rt_queue.h"
#include "rt_seams.h"
#include "rt_workspace.h"

#include "libdesktop/sys/sync.h"
#include "libdesktop/sys/time.h"
#include "libdesktop/sys/transfer.h"
#include "libdesktop/text/date.h"

#include <string.h>

#define REVIEW_TEST_WAIT_MS 10000

static void should_quote_open_document_edits_in_a_note(rt_test_run* run)
{
	dd_string path = {0};
	const dd_string disk = dd_string_cstr("first\non disk\n");
	if (!rt_test_file(run, dd_string_cstr("note.c"), &path) ||
	    !rt_test_write_file(run, path, ld_view_u8_make(disk.p, disk.len)))
	{
		return;
	}
	rt_doc* doc = NULL;
	if (!rt_test_expect_true(run, rt_doc_new(path, &doc) == DD_OK, dd_string_cstr("opened note's document")))
	{
		return;
	}
	txt_buffer* buffer = rt_doc_buffer(doc);
	const dd_string unsaved = dd_string_cstr("first\nunsaved edit");
	if (!rt_test_expect_true(run, txt_buffer_set_text(buffer, unsaved) == DD_OK, dd_string_cstr("edited the buffer")))
	{
		rt_doc_free(doc);
		return;
	}
	rt_app* app = rt_state();
	const rt_docs saved_docs = app->docs;
	app->docs = (rt_docs){.active = RT_RESIDENT_DOCUMENTS};
	(void)rt_docs_add(&app->docs, doc);
	const size_t index = app->notes.count;
	const uint32_t previous_id = app->notes.next_id;
	uint32_t with_document = 0;
	const dd_string text = dd_string_cstr("Check this");
	const dd_status open_status = rt_review_note_add(path, 1, text, &with_document);
	rt_doc_free(rt_docs_remove(&app->docs, doc));
	if (rt_test_expect_true(run, open_status == DD_OK, dd_string_cstr("added note with the document open")))
	{
		rt_test_expect_equal_string(run, dd_string_cstr("unsaved edit"), app->notes.items[index].context,
		                            dd_string_cstr("context survives closing the document"));
		(void)rt_review_note_remove(with_document);
	}
	uint32_t without_document = 0;
	const dd_status closed_status = rt_review_note_add(path, 1, text, &without_document);
	if (rt_test_expect_true(run, closed_status == DD_OK, dd_string_cstr("added note with the document closed")))
	{
		rt_test_expect_equal_size(run, 0, app->notes.items[index].context.len,
		                          dd_string_cstr("no context taken from disk"));
		(void)rt_review_note_remove(without_document);
	}
	app->notes.next_id = previous_id;
	app->docs = saved_docs;
	rt_review_stop();
}

static rt_signal make_signal(rt_signal_kind kind, rt_signal_level level, int32_t line, dd_string message, dd_string evidence)
{
	rt_signal s;
	memset(&s, 0, sizeof s);
	s.kind = kind;
	s.level = level;
	s.line = line;
	s.other_line = -1;
	s.message = message;
	s.evidence = evidence;
	return s;
}

static rev_entry make_entry(dd_string rel, dd_string key, uint64_t hash, rt_signal* signals, size_t count)
{
	rev_entry e;
	memset(&e, 0, sizeof e);
	e.path = key;
	e.key = key;
	e.rel_path = rel;
	e.repo_name = dd_string_cstr("w");
	e.code = 'M';
	e.text_hash = hash;
	e.signals = signals;
	e.signal_count = count;
	return e;
}

static void should_write_the_prompt_for_notes_and_findings(rt_test_run* run)
{
	dd_arena* arena = rt_test_arena(run);
	rt_signal c_signals[1];
	c_signals[0] = make_signal(RT_SIG_COMPLEX_FUNCTION, RT_SIGNAL_WARNING, 9, dd_string_cstr("build complexity 41"),
	                           dd_string_cstr("int build()"));
	rt_signal d_signals[1];
	d_signals[0] = make_signal(RT_SIG_MATCHER_LOOSENED, RT_SIGNAL_WARNING, 2, dd_string_cstr("the matcher loosened"),
	                           dd_string_cstr("ASSERT_TRUE(x)"));
	rev_entry entries[2];
	entries[0] = make_entry(dd_string_cstr("src/c.cpp"), dd_string_cstr("/w/src/c.cpp"), 1, c_signals, 1);
	entries[1] = make_entry(dd_string_cstr("src/d.c"), dd_string_cstr("/w/src/d.c"), 2, d_signals, 1);
	rev_model model;
	memset(&model, 0, sizeof model);
	model.entries = entries;
	model.count = 2;
	const dd_block* block = NULL;
	dd_status st = rev_model_pack(&model, arena, &block);
	if (!rt_test_expect_true(run, st == DD_OK && block != NULL, dd_string_cstr("the model packs")))
	{
		return;
	}
	rt_note notes[2];
	memset(notes, 0, sizeof notes);
	notes[0].id = 1;
	notes[0].rel_path = dd_string_cstr("src/a.c");
	notes[0].line = 4;
	notes[0].text = dd_string_cstr("Name the constant");
	notes[0].context = dd_string_cstr("    int c = 4;");
	notes[1].id = 2;
	notes[1].rel_path = dd_string_cstr("src/b.c");
	notes[1].line = -1;
	notes[1].text = dd_string_cstr("Check this");
	const bool reviewed[2] = {false, true};
	dd_string prompt;
	st = rev_prompt_write(block, notes, 2, dd_string_cstr("HEAD"), reviewed, arena, &prompt);
	if (rt_test_expect_true(run, st == DD_OK, dd_string_cstr("the prompt is written")))
	{
		rt_test_expect_equal_string(
		    run,
		    dd_string_cstr("I reviewed the changes since HEAD. Please address these review notes:\n\n1. src/a.c:5 - Name the "
		                   "constant\n   > int c = 4;\n2. src/b.c - Check this\n\nAn automated review also found:\n\n- "
		                   "src/c.cpp:10 [complex_function] build complexity 41: `int build()`\n\nFix what is wrong rather "
		                   "than weakening tests or silencing errors, and say which of these you changed and why.\n"),
		    prompt, dd_string_cstr("the prompt matches the C++ prompt byte for byte"));
	}
	rt_block_free(block);
}

static void should_say_nothing_needs_changing_when_there_is_nothing(rt_test_run* run)
{
	dd_arena* arena = rt_test_arena(run);
	rt_signal d_signals[1];
	d_signals[0] = make_signal(RT_SIG_MATCHER_LOOSENED, RT_SIGNAL_WARNING, 2, dd_string_cstr("the matcher loosened"),
	                           dd_string_cstr("ASSERT_TRUE(x)"));
	rev_entry entry = make_entry(dd_string_cstr("src/d.c"), dd_string_cstr("/w/src/d.c"), 2, d_signals, 1);
	rev_model model;
	memset(&model, 0, sizeof model);
	model.entries = &entry;
	model.count = 1;
	const dd_block* block = NULL;
	if (!rt_test_expect_true(run, rev_model_pack(&model, arena, &block) == DD_OK && block != NULL,
	                         dd_string_cstr("the model packs")))
	{
		return;
	}
	const bool reviewed[1] = {true};
	dd_string prompt;
	const dd_status st = rev_prompt_write(block, NULL, 0, dd_string_cstr("HEAD"), reviewed, arena, &prompt);
	if (rt_test_expect_true(run, st == DD_OK, dd_string_cstr("the prompt is written")))
	{
		rt_test_expect_equal_string(run, dd_string_cstr("I reviewed the changes since HEAD. Nothing needs changing.\n"), prompt,
		                            dd_string_cstr("a review with nothing left says so on the intro line"));
	}
	rt_block_free(block);
}

static void should_record_the_dependency_a_manifest_adds(rt_test_run* run)
{
	dd_arena* arena = rt_test_arena(run);
	rt_review_candidate c;
	memset(&c, 0, sizeof c);
	c.path = dd_string_cstr("/w/Cargo.toml");
	c.rel_path = dd_string_cstr("Cargo.toml");
	c.repo_name = dd_string_cstr("w");
	c.code = 'M';
	c.has_baseline = true;
	c.baseline = dd_string_cstr("[dependencies]\n");
	c.has_current = true;
	c.current = dd_string_cstr("[dependencies]\nserde = \"1.0\"\n");
	rt_signal_limits limits = rt_signal_default_limits();
	rt_signal_work work;
	memset(&work, 0, sizeof work);
	rev_build_args args;
	memset(&args, 0, sizeof args);
	args.candidates = &c;
	args.candidate_count = 1;
	args.limits = &limits;
	args.today = rt_code_today_day();
	args.work = &work;
	rev_model model;
	memset(&model, 0, sizeof model);
	dd_status st = rev_model_build(&args, arena, &model);
	if (!rt_test_expect_true(run, st == DD_OK, dd_string_cstr("the model is built")))
	{
		return;
	}
	rt_test_expect_equal_size(run, 1, model.count, dd_string_cstr("the manifest is one entry"));
	if (model.count != 1)
	{
		return;
	}
	const dd_block* block = NULL;
	st = rev_model_pack(&model, arena, &block);
	if (!rt_test_expect_true(run, st == DD_OK && block != NULL, dd_string_cstr("the model packs")))
	{
		return;
	}
	size_t entry_count = 0;
	const rev_entry_rec* entries = rev_entries_of(block, &entry_count);
	if (entry_count == 1)
	{
		size_t lines = 0;
		const rt_line_range* added =
		    dd_block_array(block, entries[0].added_ranges, sizeof(rt_line_range), _Alignof(rt_line_range), &lines);
		rt_test_expect_true(run, lines == 1 && added[0].first == 1 && added[0].last == 1,
		                    dd_string_cstr("the review retains the actual line added since the baseline"));
	}
	size_t signal_count = 0;
	const rev_signal_rec* signals = rev_signals_of(block, &signal_count);
	size_t dep_count = 0;
	const rev_dep_rec* deps = rev_deps_of(block, &dep_count);
	if (rt_test_expect_equal_size(run, 1, entry_count, dd_string_cstr("the packed model has its entry")) &&
	    rt_test_expect_equal_size(run, 1, dep_count, dd_string_cstr("the packed model has the dependency")) &&
	    entries[0].signal_count >= 1)
	{
		const rev_signal_rec* s = &signals[entries[0].signal_first + entries[0].signal_count - 1];
		rt_test_expect_equal_i64(run, (int64_t)RT_SIG_DEPENDENCY_ADDED, s->kind,
		                         dd_string_cstr("a dependency a manifest adds is recorded as added"));
		rt_test_expect_equal_string(run, dd_string_cstr("crates.io:serde"), dd_block_string(block, deps[0].key),
		                            dd_string_cstr("its key names the ecosystem and the lower-case name"));
	}
	rt_block_free(block);
}

static void should_read_a_checkpoint_by_path_ignoring_case(rt_test_run* run)
{
	dd_arena* arena = rt_test_arena(run);
	const dd_string repos[1] = {dd_string_cstr("/w")};
	const dd_string heads[1] = {dd_string_cstr("abc123")};
	const rev_checkpoint_file files[] = {
		{dd_string_cstr("/w/src/B.c"), dd_string_cstr("int b;\n"), true},
		{dd_string_cstr("/w/src/deleted.c"), {0}, false},
		{dd_string_cstr("/w/src/empty.c"), {0}, true},
	};
	const dd_block* block = NULL;
	const dd_status st = rev_checkpoint_pack(42, repos, heads, 1, files, 3, arena, &block);
	if (!rt_test_expect_true(run, st == DD_OK && block != NULL, dd_string_cstr("the checkpoint packs")))
	{
		return;
	}
	dd_string head;
	if (rt_test_expect_true(run, rt_review_checkpoint_head(block, dd_string_cstr("/w"), &head),
	                        dd_string_cstr("the repository's HEAD is kept")))
	{
		rt_test_expect_equal_string(run, dd_string_cstr("abc123"), head, dd_string_cstr("the HEAD is the one kept"));
	}
	rt_test_expect_equal_size(run, 3, rt_review_kept_count(block), dd_string_cstr("all recorded paths are kept"));
	dd_string text;
	bool exists = false;
	if (rt_test_expect_true(run, rt_review_kept_text(block, dd_string_cstr("/w/src/b.c"), &text, &exists) && exists,
	                        dd_string_cstr("a path finds its kept text whatever the case")))
	{
		rt_test_expect_equal_string(run, dd_string_cstr("int b;\n"), text, dd_string_cstr("the text is the one kept"));
	}
	rt_test_expect_true(run, rt_review_kept_text(block, files[1].key, &text, &exists) && !exists,
	                    dd_string_cstr("a deleted file is recorded as absent"));
	rt_test_expect_true(run, rt_review_kept_text(block, files[2].key, &text, &exists) && exists && text.len == 0,
	                    dd_string_cstr("an empty file is recorded as present"));
	rt_test_expect_true(run, !rt_review_kept_text(block, dd_string_cstr("/w/src/unknown.c"), &text, &exists),
	                    dd_string_cstr("an unrecorded file has no checkpoint entry"));
	rt_block_free(block);
}

static void should_key_a_path_with_forward_slashes(rt_test_run* run)
{
	dd_arena* arena = rt_test_arena(run);
	dd_string key;
	const dd_status st = rt_review_path_key(arena, dd_string_cstr("C:\\w\\src\\a.c"), &key);
	if (rt_test_expect_true(run, st == DD_OK, dd_string_cstr("the key is made")))
	{
		rt_test_expect_equal_string(run, dd_string_cstr("C:/w/src/a.c"), key, dd_string_cstr("the key has '/' between its parts"));
	}
}

static void should_label_the_checkpoint_in_local_time(rt_test_run* run)
{
	const txt_date local = txt_date_from_day((txt_day){.year = 2020, .month = 1, .day = 5, .hour = 3, .minute = 4});
	int64_t utc = 0;
	if (!rt_test_expect_true(run, sys_local_to_utc((int64_t)local.intervals, &utc) == DD_OK,
	                         dd_string_cstr("the fixture converts to UTC")))
	{
		return;
	}
	const int64_t seconds = (utc - (int64_t)TXT_DATE_OFFSET_1970) / (int64_t)TXT_DATE_INTERVALS_PER_SECOND;
	dd_arena* arena = rt_test_arena(run);
	const dd_block* block = NULL;
	if (!rt_test_expect_true(run, rev_checkpoint_pack(seconds, NULL, NULL, 0, NULL, 0, arena, &block) == DD_OK,
	                         dd_string_cstr("the checkpoint packs")))
	{
		return;
	}
	rt_app* app = rt_state();
	rt_input* const saved = app->checkpoint.input;
	rt_input input;
	rt_input_init(&input, block);
	app->checkpoint.input = &input;
	dd_string label = {0};
	const dd_status status = rt_review_baseline_label(arena, &label);
	app->checkpoint.input = saved;
	rt_input_release(&input);
	if (rt_test_expect_true(run, status == DD_OK, dd_string_cstr("the checkpoint has a label")))
	{
		rt_test_expect_equal_string(run, dd_string_cstr("the checkpoint on Sun 03:04"), label,
		                            dd_string_cstr("the label uses the local weekday and clock"));
	}
}

// Sets a checkpoint as its job's result would: true when it is the one installed.
static bool set_checkpoint(rt_test_run* run, uint32_t generation)
{
	const dd_block* block = NULL;
	if (rev_checkpoint_pack((int64_t)generation, NULL, NULL, 0, NULL, 0, rt_test_arena(run), &block) != DD_OK)
	{
		return false;
	}
	rt_app* app = rt_state();
	app->checkpoint.generation = generation;
	rt_review_checkpoint_job_done((rt_ticket){RT_JOB_CHECKPOINT, generation}, block);
	return app->checkpoint.input != NULL && app->checkpoint.input->block == block;
}

static void should_hold_no_more_however_often_the_checkpoint_is_set(rt_test_run* run)
{
	enum
	{
		SETS = 10000
	};
	const dd_tally* tally = &rt_test_of(run)->tally;
	bool installed = set_checkpoint(run, 1);
	const uint64_t first_count = tally->live_count;
	const uint64_t first_bytes = tally->live_bytes;
	for (uint32_t g = 2; g <= SETS && installed; ++g)
	{
		installed = set_checkpoint(run, g);
	}
	rt_test_expect_true(run, installed, dd_string_cstr("each checkpoint set is the one installed"));
	rt_test_expect_equal_size(run, (size_t)first_count, (size_t)tally->live_count,
	                          dd_string_cstr("as many allocations are live after the last set as after the first"));
	rt_test_expect_equal_size(run, (size_t)first_bytes, (size_t)tally->live_bytes,
	                          dd_string_cstr("as many bytes are live after the last set as after the first"));

	// A review still reading an older checkpoint keeps it while newer ones are set, and lets it go when done.
	rt_input* read = rt_state()->checkpoint.input;
	rt_input_retain(read);
	const dd_block* kept = read->block;
	for (uint32_t g = SETS + 1; g <= SETS + 4 && installed; ++g)
	{
		installed = set_checkpoint(run, g);
	}
	rt_test_expect_true(run, installed && read->block == kept,
	                    dd_string_cstr("newer checkpoints are installed while a review reads an older one"));
	rt_input_release(read);
	rt_test_expect_true(run, rt_input_is_free(read),
	                    dd_string_cstr("the older checkpoint is freed when the review is done"));
	rt_review_stop();
}

// ---- The checkpoint's job, with git and the window's mailbox faked --------------------------------------------------

typedef struct checkpoint_fake
{
	sys_event announced; // set by each post: a job has delivered
	sys_event gate;      // holds the checkpoint's strand until it is set
} checkpoint_fake;

static dd_status checkpoint_post(void* ctx, uint64_t token, int64_t value)
{
	(void)token;
	(void)value;
	sys_event_set(&((checkpoint_fake*)ctx)->announced);
	return DD_OK;
}

// git as it answers in a repository with one changed file and one untracked folder; its other runs say nothing.
static dd_status checkpoint_git(void* ctx, const rt_proc_request* request, dd_arena* scratch, int32_t* exit_code,
                                dd_error* error)
{
	(void)ctx;
	(void)scratch;
	(void)error;
	static const char* const status[] = {
		"# branch.oid 0123456789abcdef0123456789abcdef01234567",
		"# branch.head main",
		"1 .M N... 100644 100644 100644 aaaa bbbb changed.c",
		"? new/",
	};
	bool status_run = false;
	for (size_t i = 0; i < request->args.len; ++i)
	{
		status_run = status_run || dd_string_eq(request->args.p[i], dd_string_cstr("--porcelain=v2"));
	}
	for (size_t i = 0; status_run && request->on_line != NULL && i < sizeof status / sizeof status[0]; ++i)
	{
		request->on_line(request->ctx, dd_string_cstr(status[i]));
	}
	*exit_code = 0;
	return DD_OK;
}

// A job that holds the checkpoint's strand until the gate opens.
static void checkpoint_hold(void* ctx, rt_ticket ticket)
{
	checkpoint_fake* fake = ctx;
	(void)sys_event_wait(&fake->gate, REVIEW_TEST_WAIT_MS);
	rt_job_deliver(&rt_state()->jobs, ticket, NULL);
}

// Takes the next result of kind, waiting for its announcement.
static bool checkpoint_take(rt_test_run* run, checkpoint_fake* fake, rt_job_kind kind, rt_ticket* ticket,
                            const dd_block** result)
{
	while (!rt_job_take(&rt_state()->jobs, kind, ticket, result))
	{
		if (!rt_test_expect_true(run, sys_event_wait(&fake->announced, REVIEW_TEST_WAIT_MS) == DD_OK,
		                         dd_string_cstr("the job delivers")))
		{
			return false;
		}
	}
	return true;
}

// The save copies what the status names and returns; the job lists the untracked folder as it reads the files. A file
// the folder gains after the save, before the job runs, is kept: the window never waits on the listing.
static void checkpoint_save_and_take(rt_test_run* run, checkpoint_fake* fake, dd_string later)
{
	rt_app* app = rt_state();
	rt_ticket ticket;
	const dd_block* result = NULL;
	if (!rt_test_expect_true(run, rt_workspace_status() == DD_OK, dd_string_cstr("the status run starts")) ||
	    !checkpoint_take(run, fake, RT_JOB_GIT, &ticket, &result))
	{
		return;
	}
	rt_workspace_job_done(ticket, result);
	rt_repo_status status;
	if (!rt_test_expect_true(run, rt_workspace_repo_status(0, &status) && status.known,
	                         dd_string_cstr("the repository's status is known")))
	{
		return;
	}

	const rt_ticket held = rt_job_begin(&app->jobs, RT_JOB_CHECKPOINT);
	if (!rt_test_expect_true(run, rt_job_run(&app->jobs, held, checkpoint_hold, fake) == DD_OK,
	                         dd_string_cstr("the checkpoint's strand is held")))
	{
		return;
	}
	const dd_status saved = rt_review_checkpoint_save();
	static const char two[] = "int two;\n";
	const bool written = rt_test_write_file(run, later, ld_view_u8_make((const uint8_t*)two, sizeof two - 1));
	sys_event_set(&fake->gate);
	if (!rt_test_expect_true(run, saved == DD_OK && written, dd_string_cstr("the checkpoint's job is started")) ||
	    !checkpoint_take(run, fake, RT_JOB_CHECKPOINT, &ticket, &result))
	{
		return;
	}
	rt_block_free(result);
	if (!checkpoint_take(run, fake, RT_JOB_CHECKPOINT, &ticket, &result))
	{
		return;
	}
	rt_review_checkpoint_job_done(ticket, result);
	dd_string text = {0};
	if (rt_test_expect_true(run, rt_review_checkpoint_text(later, &text),
	                        dd_string_cstr("a file the untracked folder gains before the job runs is kept")))
	{
		rt_test_expect_equal_string(run, dd_string_cstr(two), text, dd_string_cstr("its text is the one on disk"));
	}
}

static void should_list_an_untracked_folder_on_the_checkpoint_job(rt_test_run* run)
{
	static const char ref[] = "ref: refs/heads/main\n";
	static const char one[] = "int one;\n";
	dd_string head = {0};
	dd_string changed = {0};
	dd_string first = {0};
	dd_string later = {0};
	dd_string git = {0};
	dd_error error;
	memset(&error, 0, sizeof error);
	if (!rt_test_file(run, dd_string_cstr("ckpt/repo/.git/HEAD"), &head) ||
	    !rt_test_file(run, dd_string_cstr("ckpt/repo/changed.c"), &changed) ||
	    !rt_test_file(run, dd_string_cstr("ckpt/repo/new/one.c"), &first) ||
	    !rt_test_file(run, dd_string_cstr("ckpt/repo/new/two.c"), &later) ||
	    !rt_test_file(run, dd_string_cstr("ckpt/no-git.exe"), &git) ||
	    !rt_test_expect_true(run,
	                         sys_dir_create_chain(rt_path_parent(head), &error) == DD_OK &&
	                             sys_dir_create_chain(rt_path_parent(first), &error) == DD_OK,
	                         dd_string_cstr("the repository's folders are made")) ||
	    !rt_test_write_file(run, head, ld_view_u8_make((const uint8_t*)ref, sizeof ref - 1)) ||
	    !rt_test_write_file(run, changed, ld_view_u8_make((const uint8_t*)one, sizeof one - 1)) ||
	    !rt_test_write_file(run, first, ld_view_u8_make((const uint8_t*)one, sizeof one - 1)))
	{
		return;
	}
	rt_app* app = rt_state();
	if (!rt_test_expect_true(run,
	                         rt_workspace_scan(rt_path_parent(rt_path_parent(head))) == DD_OK &&
	                             app->workspace.repo_count == 1,
	                         dd_string_cstr("the folder is one repository")))
	{
		rt_workspace_reset();
		return;
	}
	checkpoint_fake fake;
	memset(&fake, 0, sizeof fake);
	const rt_seams original = *rt_seams_get();
	rt_seams seams = original;
	seams.ctx = &fake;
	seams.post = checkpoint_post;
	seams.run_process = checkpoint_git;
	// The status takes git's path from the history's state; a path in the case's arena leaves the state's text alone
	rt_git_state* history = &app->history;
	const bool located = history->located;
	const dd_string saved_git = history->git;
	const uint32_t invalid = app->flow.invalid;
	if (rt_test_expect_true(run,
	                        sys_event_init(&fake.announced, false, false, &error) == DD_OK &&
	                            sys_event_init(&fake.gate, true, false, &error) == DD_OK &&
	                            rt_jobs_start(&app->jobs, 2, &error) == DD_OK,
	                        dd_string_cstr("the scheduler starts")))
	{
		history->located = true;
		history->git = git;
		rt_seams_set(&seams);
		checkpoint_save_and_take(run, &fake, later);
		// An early return leaves the strand held: the gate opens before the stop waits for it
		sys_event_set(&fake.gate);
		rt_jobs_stop(&app->jobs);
		rt_seams_set(&original);
		history->git = saved_git;
		history->located = located;
	}
	sys_event_destroy(&fake.gate);
	sys_event_destroy(&fake.announced);
	rt_review_stop();
	rt_workspace_reset();
	app->flow.invalid = invalid;
}

static void should_treat_a_test_path_as_one(rt_test_run* run)
{
	rt_test_expect_true(run, rev_is_test_path(dd_string_cstr("src/tests/parser.c")), dd_string_cstr("a file in a tests folder"));
	rt_test_expect_true(run, rev_is_test_path(dd_string_cstr("lib/foo_spec.ts")), dd_string_cstr("a _spec file"));
	rt_test_expect_true(run, !rev_is_test_path(dd_string_cstr("src/main.c")), dd_string_cstr("a plain source file is not a test"));
}

static void should_key_a_dependency_by_ecosystem_and_lower_name(rt_test_run* run)
{
	dd_arena* arena = rt_test_arena(run);
	const dd_string key = rev_dependency_key(arena, RT_DEPS_CRATES, dd_string_cstr("Serde"));
	rt_test_expect_equal_string(run, dd_string_cstr("crates.io:serde"), key,
	                            dd_string_cstr("the verdict cache names a dependency so"));
}

static void should_read_function_changes_from_review_block(rt_test_run* run)
{
	dd_arena* arena = rt_test_arena(run);
	rev_entry entry = make_entry(dd_string_cstr("src/calc.c"), dd_string_cstr("/w/src/calc.c"), 1, NULL, 0);
	rt_function_change fn;
	memset(&fn, 0, sizeof fn);
	fn.name = dd_string_cstr("compute");
	fn.scope = dd_string_cstr("");
	fn.line = 4;
	fn.end_line = 12;
	fn.old_complexity = 1;
	fn.new_complexity = 4;
	fn.old_nesting = 0;
	fn.new_nesting = 2;
	fn.old_lines = 3;
	fn.new_lines = 9;
	entry.functions = &fn;
	entry.function_count = 1;
	rev_model model;
	memset(&model, 0, sizeof model);
	model.entries = &entry;
	model.count = 1;
	const dd_block* block = NULL;
	if (!rt_test_expect_true(run, rev_model_pack(&model, arena, &block) == DD_OK && block != NULL,
	                        dd_string_cstr("model packs with function changes")))
	{
		return;
	}
	rt_app* app = rt_state();
	const dd_block* saved_block = app->review.block;
	const size_t saved_count = app->review.entry_count;
	app->review.block = block;
	app->review.entry_count = 1;

	rt_test_expect_equal_size(run, 0, rt_review_functions_of(dd_string_cstr("/w/src/missing.c"), NULL, 0),
	                          dd_string_cstr("missing file has zero functions"));
	rt_test_expect_equal_size(run, 1, rt_review_functions_of(dd_string_cstr("/w/src/calc.c"), NULL, 0),
	                          dd_string_cstr("reports function count"));
	rt_function_change got;
	memset(&got, 0, sizeof got);
	rt_test_expect_equal_size(run, 1, rt_review_functions_of(dd_string_cstr("/w/src/calc.c"), &got, 1),
	                          dd_string_cstr("reads one function change"));
	rt_test_expect_equal_string(run, dd_string_cstr("compute"), got.name, dd_string_cstr("function name"));
	rt_test_expect_equal_i64(run, 4, got.line, dd_string_cstr("function line"));
	rt_test_expect_equal_i64(run, 1, got.old_complexity, dd_string_cstr("old complexity"));
	rt_test_expect_equal_i64(run, 4, got.new_complexity, dd_string_cstr("new complexity"));
	rt_test_expect_equal_i64(run, 3, got.old_lines, dd_string_cstr("old lines"));
	rt_test_expect_equal_i64(run, 9, got.new_lines, dd_string_cstr("new lines"));

	app->review.block = saved_block;
	app->review.entry_count = saved_count;
	rt_block_free(block);
}

// ---- Stepping through the review (rt_queue.h) -----------------------------------------------------------------------

// Puts back the documents, the flow and Changes a stepping case changed (flow_tests.c's reset). Changes holds nothing:
// with no git repository it shows no file's changes, and only made its arenas.
static void reset_steps(void)
{
	rt_app* app = rt_state();
	rt_docs* docs = &app->docs;
	for (size_t i = 0; i < RT_RESIDENT_DOCUMENTS; ++i)
	{
		rt_doc_free(docs->slot[i]);
		docs->slot[i] = NULL;
	}
	docs->count = 0;
	docs->active = RT_RESIDENT_DOCUMENTS;
	docs->clock = 0;
	memset(docs->last_use, 0, sizeof docs->last_use);

	rt_flow_state* f = &app->flow;
	dd_arena_free(&f->text);
	dd_arena_free(&f->root_text);
	dd_arena_free(&f->scratch);
	memset(f, 0, sizeof *f);

	rt_changes_state* c = &app->changes;
	dd_arena_free(&c->text);
	dd_arena_free(&c->scratch);
	dd_arena_free(&c->proc);
	dd_arena_free(&c->build);
	memset(c, 0, sizeof *c);

	rt_session_free(&app->session);
	(void)rt_session_init(&app->session);
	memset(app->disk.marks, 0, sizeof app->disk.marks);
	app->docview.finding_key = 0;
	app->docview.finding_line = 0;
	rt_chrome_set_message(dd_string_cstr(""));
}

// A file in the run's folder, open as a document never read from its file (so going to it starts no read), and active.
static bool step_doc(rt_test_run* run, const char* name, dd_string* path)
{
	if (!rt_test_file(run, dd_string_cstr(name), path))
	{
		return false;
	}
	rt_doc* doc = NULL;
	if (!rt_test_expect_true(run, rt_doc_new(*path, &doc) == DD_OK, dd_string_cstr("the document is made")))
	{
		return false;
	}
	if (!rt_test_expect_true(run, txt_buffer_set_text(rt_doc_buffer(doc), dd_string_cstr("int x;\n")) == DD_OK,
	                         dd_string_cstr("the document takes its text")))
	{
		rt_doc_free(doc);
		return false;
	}
	txt_buffer_set_modified(rt_doc_buffer(doc), false);
	rt_doc_set_disk_time(doc, RT_DISK_TIME_FAILED);
	rt_docs* docs = &rt_state()->docs;
	rt_doc_free(rt_docs_add(docs, doc));
	for (size_t i = 0; i < RT_RESIDENT_DOCUMENTS; ++i)
	{
		if (docs->slot[i] == doc)
		{
			rt_flow_activate(i);
		}
	}
	return true;
}

static dd_string active_path(void)
{
	const rt_doc* doc = rt_docs_active(&rt_state()->docs);
	return doc != NULL ? rt_doc_path(doc) : dd_string_cstr("");
}

// The review a stepping case reads, swapped in for the review there was; step_review_end frees it with its marks.
typedef struct step_review
{
	const dd_block* saved_block;
	size_t saved_count;
} step_review;

static bool step_review_begin(rt_test_run* run, rev_entry* entries, size_t count, step_review* sr)
{
	rev_model model;
	memset(&model, 0, sizeof model);
	model.entries = entries;
	model.count = count;
	const dd_block* block = NULL;
	if (!rt_test_expect_true(run, rev_model_pack(&model, rt_test_arena(run), &block) == DD_OK && block != NULL,
	                         dd_string_cstr("the review packs")))
	{
		return false;
	}
	rt_app* app = rt_state();
	sr->saved_block = app->review.block;
	sr->saved_count = app->review.entry_count;
	app->review.block = block;
	app->review.entry_count = count;
	return true;
}

static void step_review_end(const step_review* sr)
{
	rt_review_stop();
	rt_app* app = rt_state();
	app->review.block = sr->saved_block;
	app->review.entry_count = sr->saved_count;
}

static rev_entry step_entry(dd_string path, const char* rel, uint64_t hash, rt_signal* signals, size_t count)
{
	rev_entry e = make_entry(dd_string_cstr(rel), path, hash, signals, count);
	for (size_t i = 0; i < count; ++i)
	{
		if (signals[i].level == RT_SIGNAL_WARNING) e.warnings += 1;
		if (signals[i].level == RT_SIGNAL_CAUTION) e.cautions += 1;
	}
	return e;
}

static void should_mark_the_file_shown_reviewed_and_go_to_the_next(rt_test_run* run)
{
	reset_steps();
	dd_string a_path, b_path;
	if (!step_doc(run, "a.c", &a_path) || !step_doc(run, "b.c", &b_path))
	{
		reset_steps();
		return;
	}
	rt_signal a_signals[1];
	a_signals[0] = make_signal(RT_SIG_COMPLEX_FUNCTION, RT_SIGNAL_WARNING, 4, dd_string_cstr("a grew"),
	                           dd_string_cstr(""));
	rt_signal b_signals[1];
	b_signals[0] = make_signal(RT_SIG_COMPLEX_FUNCTION, RT_SIGNAL_WARNING, 7, dd_string_cstr("b grew"),
	                           dd_string_cstr(""));
	rev_entry entries[2];
	entries[0] = step_entry(a_path, "a.c", 1, a_signals, 1);
	entries[1] = step_entry(b_path, "b.c", 2, b_signals, 1);
	step_review sr;
	if (!step_review_begin(run, entries, 2, &sr))
	{
		reset_steps();
		return;
	}

	rt_test_expect_true(run, rt_queue_has_target(), dd_string_cstr("the document shown is a file to mark"));
	rt_test_expect_true(run, rt_queue_mark_reviewed_next(), dd_string_cstr("the document shown is marked"));
	rt_test_expect_true(run, rt_review_is_reviewed(b_path), dd_string_cstr("the file marked is the one shown"));
	rt_test_expect_true(run, !rt_review_is_reviewed(a_path), dd_string_cstr("not the first file that needs eyes"));
	rt_test_expect_equal_string(run, a_path, active_path(), dd_string_cstr("the next file to review is shown"));

	rt_test_expect_true(run, rt_queue_mark_reviewed_next(), dd_string_cstr("the last file is marked"));
	rt_test_expect_true(run, rt_review_is_reviewed(a_path), dd_string_cstr("the last file is reviewed"));
	rt_test_expect_equal_string(
		run, dd_string_cstr("a.c reviewed: that is everything. Set a checkpoint to start the next turn from here."),
		rt_chrome_message(), dd_string_cstr("nothing is left, and the status line says so"));

	step_review_end(&sr);
	reset_steps();
}

// One step through the findings: where it went, and what the status line says.
static void expect_finding_step(rt_test_run* run, bool forward, dd_string path, int32_t line, const char* said)
{
	rt_test_expect_true(run, rt_queue_step_finding(forward), dd_string_cstr("a step goes to a finding"));
	rt_test_expect_equal_string(run, dd_string_cstr(said), rt_chrome_message(), dd_string_cstr("the status line"));
	rt_test_expect_equal_string(run, path, active_path(), dd_string_cstr("the finding's file is shown"));
	const rt_docview_state* view = &rt_state()->docview;
	rt_test_expect_true(run, view->finding_key == rt_path_key(path),
	                    dd_string_cstr("the finding is the file's chosen one"));
	rt_test_expect_equal_i64(run, line, view->finding_line, dd_string_cstr("on the finding's line"));
}

static void should_step_through_the_findings_a_line_at_a_time(rt_test_run* run)
{
	reset_steps();
	dd_string w_path, c_path;
	if (!step_doc(run, "c.c", &c_path) || !step_doc(run, "w.c", &w_path))
	{
		reset_steps();
		return;
	}
	const dd_string none = dd_string_cstr("");
	rt_signal w_signals[2];
	w_signals[0] = make_signal(RT_SIG_COMPLEX_FUNCTION, RT_SIGNAL_WARNING, 10, dd_string_cstr("w ten"), none);
	w_signals[1] = make_signal(RT_SIG_COMPLEX_FUNCTION, RT_SIGNAL_INFO, 2, dd_string_cstr("w info"), none);
	rt_signal c_signals[3];
	c_signals[0] = make_signal(RT_SIG_COMPLEX_FUNCTION, RT_SIGNAL_CAUTION, 3, dd_string_cstr("c three"), none);
	c_signals[1] = make_signal(RT_SIG_COMPLEX_FUNCTION, RT_SIGNAL_CAUTION, 10, dd_string_cstr("c ten"), none);
	c_signals[2] = make_signal(RT_SIG_COMPLEX_FUNCTION, RT_SIGNAL_CAUTION, 10, dd_string_cstr("c ten again"), none);
	rev_entry entries[2];
	entries[0] = step_entry(w_path, "w.c", 1, w_signals, 2);
	entries[1] = step_entry(c_path, "c.c", 2, c_signals, 3);
	step_review sr;
	if (!step_review_begin(run, entries, 2, &sr))
	{
		reset_steps();
		return;
	}

	// Info is not a stop, and a line is one stop however many findings it has
	expect_finding_step(run, true, w_path, 10, "1 of 3: w ten");
	expect_finding_step(run, true, c_path, 3, "2 of 3: c three");
	expect_finding_step(run, true, c_path, 10, "3 of 3: c ten");
	expect_finding_step(run, true, w_path, 10, "1 of 3: w ten");
	expect_finding_step(run, false, c_path, 10, "3 of 3: c ten");
	expect_finding_step(run, false, c_path, 3, "2 of 3: c three");

	// A reviewed file has nothing left to look at
	rt_test_expect_true(run, rt_review_set_reviewed(w_path, true) == DD_OK, dd_string_cstr("w is marked"));
	rt_test_expect_true(run, rt_review_set_reviewed(c_path, true) == DD_OK, dd_string_cstr("c is marked"));
	rt_test_expect_true(run, !rt_queue_step_finding(true), dd_string_cstr("no step is left"));
	rt_test_expect_equal_string(run, dd_string_cstr("The review found nothing left to look at."), rt_chrome_message(),
	                            dd_string_cstr("and the status line says so"));

	step_review_end(&sr);
	reset_steps();
}

static void should_step_through_the_changed_files_in_the_queue_order(rt_test_run* run)
{
	reset_steps();
	rt_test_expect_true(run, !rt_queue_step_changed_file(true), dd_string_cstr("no step when nothing changed"));
	rt_test_expect_equal_string(run, dd_string_cstr("Nothing has changed."), rt_chrome_message(),
	                            dd_string_cstr("and the status line says so"));

	dd_string s_path, t_path, w_path;
	if (!step_doc(run, "s.c", &s_path) || !step_doc(run, "t.c", &t_path) || !step_doc(run, "w.c", &w_path))
	{
		reset_steps();
		return;
	}
	rt_signal w_signals[1];
	w_signals[0] = make_signal(RT_SIG_COMPLEX_FUNCTION, RT_SIGNAL_WARNING, 1, dd_string_cstr("w grew"),
	                           dd_string_cstr(""));
	// In the model's order the file that needs eyes is in the middle; the queue shows it first
	rev_entry entries[3];
	entries[0] = step_entry(s_path, "s.c", 1, NULL, 0);
	entries[1] = step_entry(w_path, "w.c", 2, w_signals, 1);
	entries[2] = step_entry(t_path, "t.c", 3, NULL, 0);
	step_review sr;
	if (!step_review_begin(run, entries, 3, &sr))
	{
		reset_steps();
		return;
	}

	// With no git repository the changes cannot be shown, and each file opens in the editor
	rt_test_expect_true(run, rt_queue_step_changed_file(true), dd_string_cstr("a step from w"));
	rt_test_expect_equal_string(run, s_path, active_path(), dd_string_cstr("w is followed by s"));
	rt_test_expect_true(run, rt_queue_step_changed_file(true), dd_string_cstr("a step from s"));
	rt_test_expect_equal_string(run, t_path, active_path(), dd_string_cstr("s is followed by t"));
	rt_test_expect_true(run, rt_queue_step_changed_file(true), dd_string_cstr("a step from t"));
	rt_test_expect_equal_string(run, w_path, active_path(), dd_string_cstr("t wraps to w"));
	rt_test_expect_true(run, rt_queue_step_changed_file(false), dd_string_cstr("a step back from w"));
	rt_test_expect_equal_string(run, t_path, active_path(), dd_string_cstr("w wraps back to t"));

	step_review_end(&sr);
	reset_steps();
}

static void should_quote_open_document_edits_in_a_note_case(dd_test* t)
{
	rt_test_case(t, should_quote_open_document_edits_in_a_note);
}

static void should_write_the_prompt_for_notes_and_findings_case(dd_test* t)
{
	rt_test_case(t, should_write_the_prompt_for_notes_and_findings);
}

static void should_say_nothing_needs_changing_when_there_is_nothing_case(dd_test* t)
{
	rt_test_case(t, should_say_nothing_needs_changing_when_there_is_nothing);
}

static void should_record_the_dependency_a_manifest_adds_case(dd_test* t)
{
	rt_test_case(t, should_record_the_dependency_a_manifest_adds);
}

static void should_read_a_checkpoint_by_path_ignoring_case_case(dd_test* t)
{
	rt_test_case(t, should_read_a_checkpoint_by_path_ignoring_case);
}

static void should_label_the_checkpoint_in_local_time_case(dd_test* t)
{
	rt_test_case(t, should_label_the_checkpoint_in_local_time);
}

static void should_hold_no_more_however_often_the_checkpoint_is_set_case(dd_test* t)
{
	rt_test_case(t, should_hold_no_more_however_often_the_checkpoint_is_set);
}

static void should_list_an_untracked_folder_on_the_checkpoint_job_case(dd_test* t)
{
	rt_test_case(t, should_list_an_untracked_folder_on_the_checkpoint_job);
}

static void should_key_a_path_with_forward_slashes_case(dd_test* t)
{
	rt_test_case(t, should_key_a_path_with_forward_slashes);
}

static void should_treat_a_test_path_as_one_case(dd_test* t)
{
	rt_test_case(t, should_treat_a_test_path_as_one);
}

static void should_key_a_dependency_by_ecosystem_and_lower_name_case(dd_test* t)
{
	rt_test_case(t, should_key_a_dependency_by_ecosystem_and_lower_name);
}

static void should_read_function_changes_from_review_block_case(dd_test* t)
{
	rt_test_case(t, should_read_function_changes_from_review_block);
}

static void should_mark_the_file_shown_reviewed_and_go_to_the_next_case(dd_test* t)
{
	rt_test_case(t, should_mark_the_file_shown_reviewed_and_go_to_the_next);
}

static void should_step_through_the_findings_a_line_at_a_time_case(dd_test* t)
{
	rt_test_case(t, should_step_through_the_findings_a_line_at_a_time);
}

static void should_step_through_the_changed_files_in_the_queue_order_case(dd_test* t)
{
	rt_test_case(t, should_step_through_the_changed_files_in_the_queue_order);
}

static const dd_test_case cases[] = {
	{"should_quote_open_document_edits_in_a_note", should_quote_open_document_edits_in_a_note_case},
	{"should_write_the_prompt_for_notes_and_findings", should_write_the_prompt_for_notes_and_findings_case},
	{"should_say_nothing_needs_changing_when_there_is_nothing", should_say_nothing_needs_changing_when_there_is_nothing_case},
	{"should_record_the_dependency_a_manifest_adds", should_record_the_dependency_a_manifest_adds_case},
	{"should_read_a_checkpoint_by_path_ignoring_case", should_read_a_checkpoint_by_path_ignoring_case_case},
	{"should_label_the_checkpoint_in_local_time", should_label_the_checkpoint_in_local_time_case},
	{"should_hold_no_more_however_often_the_checkpoint_is_set",
	 should_hold_no_more_however_often_the_checkpoint_is_set_case},
	{"should_list_an_untracked_folder_on_the_checkpoint_job",
	 should_list_an_untracked_folder_on_the_checkpoint_job_case},
	{"should_key_a_path_with_forward_slashes", should_key_a_path_with_forward_slashes_case},
	{"should_treat_a_test_path_as_one", should_treat_a_test_path_as_one_case},
	{"should_key_a_dependency_by_ecosystem_and_lower_name", should_key_a_dependency_by_ecosystem_and_lower_name_case},
	{"should_read_function_changes_from_review_block", should_read_function_changes_from_review_block_case},
	{"should_mark_the_file_shown_reviewed_and_go_to_the_next",
	 should_mark_the_file_shown_reviewed_and_go_to_the_next_case},
	{"should_step_through_the_findings_a_line_at_a_time", should_step_through_the_findings_a_line_at_a_time_case},
	{"should_step_through_the_changed_files_in_the_queue_order",
	 should_step_through_the_changed_files_in_the_queue_order_case},
};

const dd_test_suite rt_review_suite = {"review", cases, sizeof cases / sizeof cases[0]};
