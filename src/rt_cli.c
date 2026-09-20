// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Owner: WP2. The command-line modes. /test, /spell, /projects, /index, /audit and /audit-json print what the C++
// program prints and return its exit code; nothing here writes configuration. The agent's sessions are libdesktop's:
// they are recognised here, and a plain path argument is the window's starting folder or file.

#include "rt_cli.h"

#include "rt_app.h"
#include "rt_audit.h"
#include "rt_code.h"
#include "rt_disk.h"
#include "rt_explore.h"
#include "rt_index.h"
#include "rt_path.h"
#include "rt_projects.h"
#include "rt_quick.h"
#include "rt_refs.h"
#include "rt_rindex.h"
#include "rt_sys.h"
#include "rt_util.h"
#include "rt_workspace.h"

#include "libdesktop/platform/shell.h"
#include "libdesktop/platform/system.h"
#include "libdesktop/ui/agent.h"
#include "libdesktop/sys/console.h"
#include "libdesktop/sys/info.h"
#include "libdesktop/sys/locale.h"
#include "libdesktop/sys/path.h"
#include "libdesktop/sys/thread.h"
#include "libdesktop/sys/time.h"

#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

// A job's result is waited for this long, polled every cli_poll_ms: a job that never answers ends its mode, on stderr.
static const uint64_t cli_wait_ns = UINT64_C(60) * UINT64_C(1000000000);
static const uint32_t cli_poll_ms = 5;

enum
{
	// quick_open.cpp's time_query asks each query this many times.
	CLI_QUERY_RUNS = 25,
	// The commits /audit reads in each repository when /commits: names none (app.cpp).
	CLI_COMMITS_DEFAULT = 30,
	CLI_MIB = 1024 * 1024,
};

// The scratch of the modes, each restored to its mark when the mode ends. The paths rt_cli_path_argument returns are
// copied into cli_path_arena, which nothing restores or frees, so they last for the run.
static dd_arena cli_arena;
static dd_arena cli_path_arena;
static bool cli_arenas_ready;
// The console is made UTF-8 once per run, before its first text (design S3).
static bool cli_utf8_ready;

static void cli_arenas_init(void)
{
	if (cli_arenas_ready) return;
	dd_arena_init_growable(&cli_arena, rt_alloc(), 0);
	dd_arena_init_growable(&cli_path_arena, rt_alloc(), 0);
	cli_arenas_ready = true;
}

// ---- Words ----

static uint8_t cli_lower(const uint8_t c)
{
	return (uint8_t)(c >= 'A' && c <= 'Z' ? c + ('a' - 'A') : c);
}

// ASCII case-insensitive equality with a literal, as core::icmp reads the command words.
static bool cli_icase_equal(const dd_string text, const char* word)
{
	const dd_string want = dd_string_cstr(word);
	if (text.len != want.len) return false;
	for (size_t i = 0; i < text.len; ++i)
	{
		if (cli_lower(text.p[i]) != cli_lower(want.p[i])) return false;
	}
	return true;
}

static bool cli_starts_with(const dd_string text, const char* prefix)
{
	const dd_string head = dd_string_cstr(prefix);
	return text.len >= head.len && (head.len == 0 || memcmp(text.p, head.p, head.len) == 0);
}

static bool cli_contains(const dd_string text, const char* part)
{
	const dd_string want = dd_string_cstr(part);
	for (size_t i = 0; i + want.len <= text.len; ++i)
	{
		if (memcmp(text.p + i, want.p, want.len) == 0) return true;
	}
	return false;
}

// The place of the first colon in text, or SIZE_MAX when there is none.
static size_t cli_colon(const dd_string text)
{
	for (size_t i = 0; i < text.len; ++i)
	{
		if (text.p[i] == ':') return i;
	}
	return SIZE_MAX;
}

// What follows the first colon of text; empty when there is none.
static dd_string cli_after_colon(const dd_string text)
{
	const size_t colon = cli_colon(text);
	return colon == SIZE_MAX ? dd_string_make(NULL, 0) : ld_string_sub(text, colon + 1, text.len - colon - 1);
}

// The words that name a console mode, as parse_command_line reads them: whole words without regard to case, or prefixes
// that keep their case.
static bool cli_names_console_mode(const dd_string word)
{
	static const char* const whole[] = {"/test",   "--test", "/projects", "--projects",  "/index",
	                                    "--index", "/audit", "--audit",   "/audit-json", "--audit-json"};
	static const char* const prefixes[] = {"/projects:", "--projects:", "/spell:",  "--spell:",     "/index:",
	                                       "--index:",   "/audit:",     "--audit:", "/audit-json:", "--audit-json:"};
	for (size_t i = 0; i < sizeof whole / sizeof whole[0]; ++i)
	{
		if (cli_icase_equal(word, whole[i])) return true;
	}
	for (size_t i = 0; i < sizeof prefixes / sizeof prefixes[0]; ++i)
	{
		if (cli_starts_with(word, prefixes[i])) return true;
	}
	return false;
}

static bool cli_is_self_test(const dd_string word)
{
	return cli_icase_equal(word, "/test") || cli_icase_equal(word, "--test");
}

// /commits: and /since:, which only the audit modes read.
static bool cli_names_audit_option(const dd_string word)
{
	return cli_starts_with(word, "/commits:") || cli_starts_with(word, "--commits:") ||
	       cli_starts_with(word, "/since:") || cli_starts_with(word, "--since:");
}

// A word a path may be: not a switch, which starts with - or, where paths are Windows', with /.
static bool cli_is_plain(const dd_string word)
{
	return !cli_starts_with(word, "-") && (!cli_starts_with(word, "/") || !rt_host_is_windows());
}

// The path a window opens on, by parse_command_line's rule: a word that is neither a mode, an option nor a switch.
static bool cli_is_path_word(const dd_string word)
{
	return word.len != 0 && !cli_names_console_mode(word) && !cli_names_audit_option(word) && cli_is_plain(word);
}

static bool cli_has_console_word(const dd_view_string args)
{
	for (size_t i = 1; i < args.len; ++i)
	{
		if (cli_names_console_mode(args.p[i])) return true;
	}
	return false;
}

static bool cli_has_self_test_word(const dd_view_string args)
{
	for (size_t i = 1; i < args.len; ++i)
	{
		if (cli_is_self_test(args.p[i])) return true;
	}
	return false;
}

// core::to_int: a leading integer with an optional minus; zero when there is none, or when it does not fit an int.
static int32_t cli_to_int(const dd_string text)
{
	size_t i = 0;
	const bool negative = text.len > 0 && text.p[0] == '-';
	if (negative) i = 1;
	if (i >= text.len || text.p[i] < '0' || text.p[i] > '9') return 0;
	int64_t value = 0;
	for (; i < text.len && text.p[i] >= '0' && text.p[i] <= '9'; ++i)
	{
		value = value * 10 + (text.p[i] - '0');
		if (value > (int64_t)INT32_MAX + 1) return 0;
	}
	if (negative) value = -value;
	if (value > INT32_MAX || value < INT32_MIN) return 0;
	return (int32_t)value;
}

rt_cli_audit_options rt_cli_audit_options_of(const dd_view_string args)
{
	rt_cli_audit_options options = {CLI_COMMITS_DEFAULT, dd_string_make(NULL, 0)};
	for (size_t i = 1; i < args.len; ++i)
	{
		const dd_string word = args.p[i];
		if (cli_starts_with(word, "/commits:") || cli_starts_with(word, "--commits:"))
		{
			const int32_t commits = cli_to_int(cli_after_colon(word));
			if (commits > 0) options.commits = (size_t)commits;
		}
		if (cli_starts_with(word, "/since:") || cli_starts_with(word, "--since:"))
			options.since = cli_after_colon(word);
	}
	return options;
}

// ---- Folders and paths ----

// The current folder, normalised and written into arena: sys's SYS_FOLDER_CURRENT, which C++'s current_directory() is.
static dd_status cli_current_folder(dd_arena* arena, dd_string* out)
{
	const dd_slice_u8 storage = dd_arena_bytes(arena, RT_PATH_MAX);
	if (storage.p == NULL) return DD_NO_MEMORY;
	dd_string text = {NULL, 0};
	dd_error error;
	memset(&error, 0, sizeof error);
	const dd_status status = rt_ld_status(sys_folder_path(SYS_FOLDER_CURRENT, rt_sys_storage(storage), &text, &error));
	if (status != DD_OK) return status;
	return rt_path_normalize(rt_ld_text(text), arena, out);
}

// The folder a mode names: the one written, normalised, or the current folder when none is written.
static dd_status cli_folder_of(const dd_string given, dd_arena* arena, dd_string* out)
{
	if (given.len == 0) return cli_current_folder(arena, out);
	return rt_path_normalize(given, arena, out);
}

// The path a plain word names, as command_line_path has it: "." is the current folder, an absolute path is itself,
// and any other is made absolute from the current folder.
static dd_status cli_path_of_word(const dd_string word, dd_arena* arena, dd_string* out)
{
	if (dd_string_eq(word, dd_string_cstr("."))) return cli_current_folder(arena, out);
	if (rt_path_is_absolute(word)) return rt_path_normalize(word, arena, out);
	dd_string folder = {NULL, 0};
	const dd_status status = cli_current_folder(arena, &folder);
	return status != DD_OK ? status : rt_path_join(arena, folder, word, out);
}

// ---- Output ----

// The one writer of the console modes: every line a mode prints or reports goes through it, as the text is.
static void cli_write(const sys_stream stream, const dd_string text)
{
	if (!cli_utf8_ready)
	{
		dd_error mode_error;
		memset(&mode_error, 0, sizeof mode_error);
		(void)sys_console_use_utf8(&mode_error);
		cli_utf8_ready = true;
	}
	dd_error write_error;
	memset(&write_error, 0, sizeof write_error);
	(void)sys_console_write_text(stream, text, &write_error);
}

// A failed step of a mode, named on stderr: a wait that ran out, a job that gave no result, or its status.
static void cli_report(const char* mode, const char* what, const dd_status status)
{
	char line[512];
	if (status == DD_TIMEOUT)
	{
		(void)snprintf(line, sizeof line, "rethinkify: %s: %s did not answer within 60 seconds.\n", mode, what);
	}
	else if (status == DD_IO)
	{
		(void)snprintf(line, sizeof line, "rethinkify: %s: %s gave no result.\n", mode, what);
	}
	else
	{
		const dd_string name = dd_status_name(status);
		(void)snprintf(line, sizeof line, "rethinkify: %s: %s failed: %.*s.\n", mode, what, (int)name.len,
		               (const char*)name.p);
	}
	cli_write(SYS_STREAM_ERR, dd_string_make((const uint8_t*)line, strlen(line)));
}

// Text a mode builds in the arena and writes once it is whole.
typedef struct cli_text
{
	dd_arena* arena;
	uint8_t* p;
	size_t len;
	size_t cap;
	bool failed;
} cli_text;

static void cli_text_reserve(cli_text* t, const size_t extra)
{
	if (t->failed || extra <= t->cap - t->len) return;
	size_t want = t->cap == 0 ? 1024 : t->cap * 2;
	while (want - t->len < extra) want *= 2;
	uint8_t* grown = dd_arena_grow(t->arena, t->p, t->cap, want, 1);
	if (grown == NULL)
	{
		t->failed = true;
		return;
	}
	t->p = grown;
	t->cap = want;
}

static void cli_text_bytes(cli_text* t, const void* data, const size_t n)
{
	cli_text_reserve(t, n);
	if (t->failed || n == 0) return;
	memcpy(t->p + t->len, data, n);
	t->len += n;
}

static void cli_text_str(cli_text* t, const dd_string s)
{
	cli_text_bytes(t, s.p, s.len);
}

static void cli_text_cstr(cli_text* t, const char* s)
{
	cli_text_bytes(t, s, strlen(s));
}

// Numbers and fixed words, formatted and appended.
static void cli_text_fmt(cli_text* t, const char* fmt, ...)
{
	va_list args;
	va_start(args, fmt);
	const int needed = vsnprintf(NULL, 0, fmt, args);
	va_end(args);
	if (needed < 0)
	{
		t->failed = true;
		return;
	}
	cli_text_reserve(t, (size_t)needed + 1);
	if (t->failed) return;
	va_start(args, fmt);
	(void)vsnprintf((char*)t->p + t->len, (size_t)needed + 1, fmt, args);
	va_end(args);
	t->len += (size_t)needed;
}

// The text in single quotes, padded with spaces to width: quick_open's {:<22} of the query.
static void cli_text_quoted(cli_text* t, const dd_string text, const size_t width)
{
	cli_text_cstr(t, "'");
	cli_text_str(t, text);
	cli_text_cstr(t, "'");
	for (size_t shown = text.len + 2; shown < width; ++shown) cli_text_cstr(t, " ");
}

// ---- Jobs and the workspace ----

typedef void (*cli_job_done_fn)(rt_ticket ticket, const dd_block* result);

// Takes the deliveries of kind, waiting up to cli_wait_ns, and gives each to its module, as the shell would: the console
// has no shell to do it. It waits for the newest job of the kind, the one the mode has just started; an older one, which a
// module started on its own (a listing starts the indexes), is handed to the module as the stale delivery it is.
// DD_TIMEOUT when none came, and DD_IO when the job delivered no result or no result of it will come.
static dd_status cli_await(const rt_job_kind kind, const cli_job_done_fn job_done)
{
	rt_jobs* jobs = &rt_state()->jobs;
	const uint64_t deadline = sys_monotonic_ns() + cli_wait_ns;
	for (;;)
	{
		rt_ticket ticket = {0};
		const dd_block* result = NULL;
		if (rt_job_take(jobs, kind, &ticket, &result))
		{
			const bool current = rt_job_is_current(jobs, ticket);
			job_done(ticket, result);
			if (current) return result != NULL ? DD_OK : DD_IO;
			continue;
		}
		if (!rt_job_running(jobs, kind)) return DD_IO;
		if (sys_monotonic_ns() >= deadline) return DD_TIMEOUT;
		sys_sleep_ms(cli_poll_ms);
	}
}

// Waits for a job the mode has just started (start is its start status), reporting a failure of either as the mode's.
static bool cli_job(const char* mode, const char* what, const dd_status start, const rt_job_kind kind,
                    const cli_job_done_fn job_done)
{
	const dd_status status = start == DD_OK ? cli_await(kind, job_done) : start;
	if (status != DD_OK) cli_report(mode, what, status);
	return status == DD_OK;
}

// Makes root the workspace, with its repositories, and reads its listing on RT_JOB_DISK, which the console waits for.
static bool cli_read_listing(const char* mode, const dd_string root)
{
	const dd_status scan = rt_workspace_scan(root);
	if (scan != DD_OK)
	{
		cli_report(mode, "the folder's repositories", scan);
		return false;
	}
	return cli_job(mode, "the folder listing", rt_disk_list(), RT_JOB_DISK, rt_disk_job_done);
}

// The bytes of a packed block as kilobytes; the block's header is included.
static uint64_t cli_block_kb(const dd_block* block)
{
	return block != NULL ? block->size / 1024u : 0;
}

static int64_t cli_working_set(void)
{
	sys_memory_usage usage;
	memset(&usage, 0, sizeof usage);
	return sys_memory_usage_now(&usage) ? usage.working_set : 0;
}

static double cli_ms_since(const uint64_t start)
{
	return (double)(sys_monotonic_ns() - start) / 1e6;
}

// ---- Spelling ----

// Opens the platform's spell checker for the user's own language, when available (PF_CAP_SPELLING).
static bool cli_open_spell(pf_spell* out)
{
	*out = (pf_spell){0};
	if ((pf_capabilities() & PF_CAP_SPELLING) == 0) return false;
	return pf_spell_open(dd_string_make(NULL, 0), out) == DD_OK;
}

// "Spell checker created for {locale}.": Windows' diagnostics for a checker it made, which names the user's locale.
static dd_string cli_spell_created(dd_arena* arena)
{
	dd_string locale = dd_string_cstr("en-US");
	dd_string name = dd_string_make(NULL, 0);
	const dd_slice_u8 storage = dd_arena_bytes(arena, 128);
	if (storage.p != NULL && sys_locale_name(storage, &name) == DD_OK && name.len != 0)
	{
		uint8_t* tag = dd_arena_alloc_uninit(arena, name.len, 1);
		if (tag != NULL)
		{
			for (size_t i = 0; i < name.len; ++i) tag[i] = (uint8_t)(name.p[i] == '_' ? '-' : name.p[i]);
			locale = dd_string_make(tag, name.len);
		}
	}
	cli_text text = {arena, NULL, 0, 0, false};
	cli_text_cstr(&text, "Spell checker created for ");
	cli_text_str(&text, locale);
	cli_text_cstr(&text, ".");
	return dd_string_make(text.p, text.len);
}

// The diagnostics line, as each platform's own checker words it (C++'s spell_checker::diagnostics): Windows names the
// checker it made, macOS says nothing, and where there is no checker, which Linux never has, it says so.
static dd_string cli_spell_diagnostics(const bool available, dd_arena* arena)
{
	if (!available) return dd_string_cstr("No checker instance.");
	if (rt_host_is_windows()) return cli_spell_created(arena);
	if (dd_string_eq(rt_host_system_name(), dd_string_cstr("macOS"))) return dd_string_make(NULL, 0);
	return dd_string_cstr("No checker instance.");
}

dd_status rt_cli_spell_report(const dd_string word, const rt_cli_spell_result* spell, dd_arena* arena, dd_string* out)
{
	cli_text t = {arena, NULL, 0, 0, false};
	cli_text_cstr(&t, "Word: ");
	cli_text_str(&t, word);
	cli_text_cstr(&t, "\nAvailable: ");
	cli_text_cstr(&t, spell != NULL && spell->available ? "yes" : "no");
	cli_text_cstr(&t, "\nDiagnostics: ");
	if (spell != NULL) cli_text_str(&t, spell->diagnostics);
	cli_text_cstr(&t, "\n");
	if (spell != NULL && spell->available)
	{
		cli_text_cstr(&t, "Valid: ");
		cli_text_cstr(&t, spell->valid ? "yes" : "no");
		cli_text_cstr(&t, "\n");
		const dd_view_string suggestions = spell->suggestions;
		cli_text_cstr(&t, "Suggestions:");
		if (suggestions.len == 0) cli_text_cstr(&t, " (none)\n");
		for (size_t i = 0; i < suggestions.len; ++i)
		{
			cli_text_cstr(&t, "\n- ");
			cli_text_str(&t, suggestions.p[i]);
		}
		if (suggestions.len != 0) cli_text_cstr(&t, "\n");
	}
	if (t.failed) return DD_NO_MEMORY;
	*out = dd_string_make(t.p, t.len);
	return DD_OK;
}

// /spell:<word>: the spell diagnostics of the word, as the C++ program prints them.
static int32_t cli_print_spell(const dd_string word)
{
	cli_arenas_init();
	const dd_arena_mark mark = dd_arena_save(&cli_arena);
	pf_spell checker;
	const bool available = cli_open_spell(&checker);
	uint8_t storage[2048];
	dd_string suggestions[PF_SPELL_SUGGESTIONS];
	size_t sug_count = 0;
	bool valid = false;
	if (available)
	{
		valid = pf_spell_check(checker, word);
		if (pf_spell_suggest(checker, word, dd_slice_u8_make(storage, sizeof storage),
		                     dd_slice_string_make(suggestions, PF_SPELL_SUGGESTIONS), &sug_count) != DD_OK)
		{
			sug_count = 0;
		}
	}
	const rt_cli_spell_result spell = {
		.available = available,
		.valid = valid,
		.suggestions = dd_view_string_make(suggestions, sug_count),
		.diagnostics = cli_spell_diagnostics(available, &cli_arena),
	};
	dd_string report = {NULL, 0};
	const dd_status status = rt_cli_spell_report(word, &spell, &cli_arena, &report);
	int32_t code = 0;
	if (status == DD_OK)
	{
		cli_write(SYS_STREAM_OUT, report);
	}
	else
	{
		cli_report("/spell", "the spell report", status);
		code = 1;
	}
	dd_arena_restore(&cli_arena, mark);
	return code;
}

// ---- The modes ----

// /test and --test: tests run in the separate rethinkify_tests binary.
static int32_t cli_run_tests(void)
{
	cli_write(SYS_STREAM_ERR, dd_string_cstr("rethinkify: tests run via rethinkify_tests.\n"));
	return 1;
}

// /projects[:<folder>]: the projects the folder holds and the commands each runs, as rt_projects_console reports
// them. Nothing is run.
static int32_t cli_print_projects(const dd_string folder)
{
	cli_arenas_init();
	const dd_arena_mark mark = dd_arena_save(&cli_arena);
	int32_t code = 1;
	dd_string root = {NULL, 0};
	dd_string report = {NULL, 0};
	dd_status status = cli_folder_of(folder, &cli_arena, &root);
	if (status == DD_OK) status = rt_projects_console(root, &cli_arena, &report);
	if (status == DD_OK)
	{
		cli_write(SYS_STREAM_OUT, report);
		code = 0;
	}
	else
	{
		cli_report("/projects", "the project report", status);
	}
	dd_arena_restore(&cli_arena, mark);
	return code;
}

// /audit[:<folder>] and /audit-json: the review of the recent commits in the folder's repositories.
static int32_t cli_print_audit(const dd_string folder, const rt_cli_audit_options options, const bool json)
{
	const char* mode = json ? "/audit-json" : "/audit";
	cli_arenas_init();
	const dd_arena_mark mark = dd_arena_save(&cli_arena);
	int32_t code = 1;
	dd_string root = {NULL, 0};
	dd_status status = cli_folder_of(folder, &cli_arena, &root);
	if (status == DD_OK) status = rt_workspace_scan(root);
	if (status != DD_OK)
	{
		cli_report(mode, "the folder's repositories", status);
	}
	else
	{
		const rt_audit_options audit_options = {
			.commits = (uint32_t)options.commits,
			.since = options.since,
		};
		dd_string report = {NULL, 0};
		status = rt_audit_run_with(&audit_options, json, &cli_arena, &report);
		if (status == DD_OK)
		{
			cli_write(SYS_STREAM_OUT, report);
			code = 0;
		}
		else if (status == DD_NOT_FOUND)
		{
			cli_write(SYS_STREAM_OUT, dd_string_cstr("git was not found on PATH.\n"));
		}
		else
		{
			cli_report(mode, "the audit", status);
		}
	}
	dd_arena_restore(&cli_arena, mark);
	return code;
}

// The timed runs of one quick-open query, written as quick_open's time_query writes its line.
static bool cli_time_query(cli_text* out, const dd_string text, const rt_address_prefix prefix, uint32_t* query_number)
{
	double times[CLI_QUERY_RUNS];
	for (size_t i = 0; i < CLI_QUERY_RUNS; ++i)
	{
		const uint64_t start = sys_monotonic_ns();
		const dd_status status = rt_quick_query(prefix, text, dd_string_make(NULL, 0), ++*query_number);
		times[i] = cli_ms_since(start);
		if (status != DD_OK)
		{
			cli_report("/index", "the quick open query", status);
			return false;
		}
	}
	for (size_t i = 1; i < CLI_QUERY_RUNS; ++i)
	{
		const double value = times[i];
		size_t j = i;
		for (; j > 0 && times[j - 1] > value; --j) times[j] = times[j - 1];
		times[j] = value;
	}
	size_t results = 0;
	const rt_quick_row* rows = rt_quick_rows(&results);
	cli_text_cstr(out, "  ");
	cli_text_quoted(out, text, 22);
	cli_text_fmt(out, " %6.2f ms median %6.2f ms max  %3zu results, first ", times[CLI_QUERY_RUNS / 2],
	             times[CLI_QUERY_RUNS - 1], results);
	if (results == 0)
	{
		cli_text_cstr(out, "(none)");
	}
	else
	{
		const dd_string label = rt_quick_text(rows[0].label);
		const dd_string description = rt_quick_text(rows[0].description);
		cli_text_str(out, label);
		if (description.len != 0)
		{
			cli_text_cstr(out, " in ");
			cli_text_str(out, description);
		}
	}
	cli_text_cstr(out, "\n");
	return true;
}

// The names of the folders the listing has not read yet, joined with ", " (quick open's lazy list).
static void cli_lazy_names(cli_text* t, const dd_block* files, const rt_workspace_file* records, const size_t count)
{
	bool first = true;
	for (size_t i = 0; i < count; ++i)
	{
		if ((records[i].flags & RT_WORKSPACE_ENTRY_LAZY) == 0) continue;
		if (!first) cli_text_cstr(t, ", ");
		cli_text_str(t, dd_block_string(files, records[i].name));
		first = false;
	}
}

// workspace::is_workspace: the root is no repository, and a folder directly in it, which is no artifact folder, is one
// or holds repositories of its own.
static bool cli_is_workspace(const dd_string root, const dd_block* files, const rt_workspace_file* records,
                             const size_t count)
{
	if (rt_workspace_is_repository(root)) return false;
	for (size_t i = 0; i < count; ++i)
	{
		if ((records[i].flags & RT_WORKSPACE_ENTRY_FOLDER) == 0) continue;
		const dd_string name = dd_block_string(files, records[i].path);
		bool nested = false;
		for (size_t k = 0; k < name.len && !nested; ++k) nested = name.p[k] == '/';
		if (nested || rt_workspace_is_artifact_folder(name)) continue;
		dd_string child = {NULL, 0};
		if (rt_path_join(&cli_arena, root, name, &child) != DD_OK) return false;
		if (rt_workspace_is_repository(child) || rt_workspace_is_repository_group(child)) return true;
	}
	return false;
}

// The sources of the listing (is_indexable_source), each with its path under root; total receives their bytes.
static dd_status cli_sources(const dd_string root, const dd_block* files, const rt_workspace_file* records,
                             const size_t count, rt_source_view* sources, uint64_t* total)
{
	rt_source* list = dd_arena_array(&cli_arena, count, sizeof *list, _Alignof(rt_source));
	if (list == NULL && count != 0) return DD_NO_MEMORY;
	size_t n = 0;
	for (size_t i = 0; i < count; ++i)
	{
		if ((records[i].flags & RT_WORKSPACE_ENTRY_FOLDER) != 0) continue;
		const dd_string rel = dd_block_string(files, records[i].path);
		if (rt_code_language_of(rel) == RT_LANG_NONE) continue;
		const dd_status status = rt_path_join(&cli_arena, root, rel, &list[n].path);
		if (status != DD_OK) return status;
		list[n].size = records[i].size;
		*total += records[i].size;
		++n;
	}
	sources->p = list;
	sources->len = n;
	return DD_OK;
}

// The sample name's uses through the reverse index, and the narrowing of its text (find_references_fast).
static bool cli_references(cli_text* out, const dd_string name, const dd_block* index, const dd_block* rindex,
                           const rt_source_view sources)
{
	rt_refs_input* inputs = dd_arena_array(&cli_arena, sources.len, sizeof *inputs, _Alignof(rt_refs_input));
	if (inputs == NULL && sources.len != 0)
	{
		cli_report("/index", "the references", DD_NO_MEMORY);
		return false;
	}
	for (size_t i = 0; i < sources.len; ++i)
	{
		inputs[i] = (rt_refs_input){.file = (uint32_t)i, .path = sources.p[i].path, .rank = 3};
	}
	const uint64_t start = sys_monotonic_ns();
	rt_refs_result refs = {NULL, 0, false};
	const rt_refs_input_view views = {inputs, sources.len};
	const dd_status status = rt_refs_find_in(name, index, rindex, views, &cli_arena, &refs);
	if (status != DD_OK)
	{
		cli_report("/index", "the references", status);
		return false;
	}
	cli_text_cstr(out, "Reverse-indexed references ('");
	cli_text_str(out, name);
	cli_text_fmt(out, "'): %zu matches across %zu sources in %.2f ms\n", refs.len, sources.len, cli_ms_since(start));
	if (rindex != NULL && name.len >= 3)
	{
		const uint64_t narrow_start = sys_monotonic_ns();
		rt_u32_view candidates = {NULL, 0};
		const bool narrowed = rt_rindex_candidates_in(rindex, name, &cli_arena, &candidates);
		cli_text_cstr(out, "Trigram narrowing ('");
		cli_text_str(out, name);
		cli_text_fmt(out, "'): %zu candidate files out of %zu in %.3f ms\n", narrowed ? candidates.len : sources.len,
		             sources.len, cli_ms_since(narrow_start));
	}
	return true;
}

// The table of /index (quick_open.cpp's run_benchmark): the folder's listing and quick-open catalog, the C/C++ index,
// the reverse index, the queries over them and the Explore model. False when a step failed, which is reported.
static bool cli_index_table(const dd_string root, cli_text* out, const dd_block** reverse)
{
	cli_text_cstr(out, "Folder: ");
	cli_text_str(out, root);
	cli_text_cstr(out, "\n");

	const int64_t memory_before = cli_working_set();
	const uint64_t listing_start = sys_monotonic_ns();
	if (!cli_read_listing("/index", root)) return false;
	const double index_ms = cli_ms_since(listing_start);

	const dd_block* files = rt_workspace_files();
	size_t count = 0;
	const rt_workspace_file* records = rt_workspace_files_in(files, &count);
	size_t file_count = 0;
	size_t folder_count = 0;
	for (size_t i = 0; i < count; ++i)
	{
		if ((records[i].flags & RT_WORKSPACE_ENTRY_FOLDER) != 0) ++folder_count;
		else ++file_count;
	}
	cli_text lazy = {&cli_arena, NULL, 0, 0, false};
	cli_lazy_names(&lazy, files, records, count);
	if (lazy.failed)
	{
		cli_report("/index", "the table", DD_NO_MEMORY);
		return false;
	}

	const uint64_t catalog_start = sys_monotonic_ns();
	const dd_status catalog = rt_quick_catalog_refresh();
	if (catalog != DD_OK)
	{
		cli_report("/index", "quick open's catalog", catalog);
		return false;
	}
	const double catalog_ms = cli_ms_since(catalog_start);
	const int64_t memory_after = cli_working_set();

	const size_t repositories = rt_state()->workspace.repo_count;
	if (cli_is_workspace(root, files, records, count))
	{
		cli_text_fmt(out, "Workspace of %zu repositories", repositories);
	}
	else
	{
		cli_text_cstr(out, repositories == 0 ? "Not a repository" : "A repository");
	}
	if (lazy.len != 0)
	{
		cli_text_cstr(out, ", listed when opened: ");
		cli_text_str(out, dd_string_make(lazy.p, lazy.len));
	}
	cli_text_cstr(out, "\n");
	cli_text_fmt(out, "Index: %zu files in %zu folders in %.1f ms\n", file_count, folder_count, index_ms);
	cli_text_fmt(out, "Quick open catalog: %zu files, %" PRIu64 " KB, taken in %.2f ms\n", file_count,
	             cli_block_kb(rt_state()->quick.catalog), catalog_ms);
	cli_text_fmt(out, "Working set: %" PRId64 " MB before indexing, %" PRId64 " MB after\n", memory_before / CLI_MIB,
	             memory_after / CLI_MIB);

	cli_text_cstr(out, "Quick open, per keystroke:\n");
	uint32_t query_number = 0;
	static const char* const file_queries[] = {"a",     "app.cpp", "readme",     "libdesktop readme",   "rethinkify",
	                                           "appst", "ui/app",  "cmakelists", "cmake_project.cpp:42"};
	for (size_t i = 0; i < sizeof file_queries / sizeof file_queries[0]; ++i)
	{
		if (!cli_time_query(out, dd_string_cstr(file_queries[i]), RT_PREFIX_FILE, &query_number)) return false;
	}

	rt_source_view sources = {NULL, 0};
	uint64_t total_bytes = 0;
	const dd_status listed = cli_sources(root, files, records, count, &sources, &total_bytes);
	if (listed != DD_OK)
	{
		cli_report("/index", "the sources", listed);
		return false;
	}
	// The listing started the indexes on its own: they finish first, so the timings below are of the console's builds alone.
	rt_jobs* jobs = &rt_state()->jobs;
	if (rt_job_running(jobs, RT_JOB_INDEX)) (void)cli_await(RT_JOB_INDEX, rt_index_job_done);
	if (rt_job_running(jobs, RT_JOB_REVERSE)) (void)cli_await(RT_JOB_REVERSE, rt_rindex_job_done);
	const uint64_t index_start = sys_monotonic_ns();
	if (!cli_job("/index", "the symbol index", rt_index_build(sources), RT_JOB_INDEX, rt_index_job_done)) return false;
	const double index_job_ms = cli_ms_since(index_start);
	const uint64_t reverse_start = sys_monotonic_ns();
	const dd_status reversed = rt_rindex_scan(sources, &jobs->pool, reverse);
	if (reversed != DD_OK)
	{
		cli_report("/index", "the reverse index", reversed);
		return false;
	}
	const double reverse_ms = cli_ms_since(reverse_start);

	const dd_block* index = rt_index_input()->block;
	const dd_block* rindex = *reverse;
	size_t declarations = 0;
	(void)rt_index_symbols_in(index, &declarations);
	const size_t idents = rt_rindex_ident_count_in(rindex);
	const size_t trigrams = rt_rindex_trigram_count_in(rindex);
	const double source_mb = (double)total_bytes / CLI_MIB;
	const double index_mb_per_s = index_job_ms > 0.0 ? source_mb * 1000.0 / index_job_ms : 0.0;
	cli_text_fmt(out,
	             "Code index: %zu declarations in %zu sources (%.1f MB), total %.0f ms [index %.0f ms (%.0f MB/s), "
	             "reverse %.0f ms]; symbol CSR %" PRIu64 " KB; reverse index: %zu idents, %zu trigrams (%" PRIu64
	             " KB)\n",
	             declarations, sources.len, source_mb, index_job_ms + reverse_ms, index_job_ms, index_mb_per_s,
	             reverse_ms, cli_block_kb(index), idents, trigrams, cli_block_kb(rindex));
	cli_text_fmt(out, "Working set with the C/C++ index, reverse index and catalogs: %" PRId64 " MB\n",
	             cli_working_set() / CLI_MIB);

	cli_text_cstr(out, "Workspace symbols, per keystroke:\n");
	static const char* const symbol_queries[] = {"app_state", "make_edit", "title_bar", "complet"};
	for (size_t i = 0; i < sizeof symbol_queries / sizeof symbol_queries[0]; ++i)
	{
		if (!cli_time_query(out, dd_string_cstr(symbol_queries[i]), RT_PREFIX_WORKSPACE_SYMBOL, &query_number))
			return false;
	}

	size_t symbol_count = 0;
	const rt_symbol* symbols = rt_index_symbols_in(index, &symbol_count);
	const dd_string sample = symbol_count != 0 ? rt_index_name_in(index, symbols[symbol_count / 3].name)
	                                           : dd_string_make(NULL, 0);
	if (sample.len != 0 && !cli_references(out, sample, index, rindex, sources)) return false;

	const uint64_t explore_start = sys_monotonic_ns();
	if (!cli_job("/index", "the Explore model", rt_explore_build(), RT_JOB_EXPLORE, rt_explore_job_done)) return false;
	const double explore_ms = cli_ms_since(explore_start);
	rt_explore_counts explore_counts;
	(void)rt_explore_counts_of(rt_explore_model(), &explore_counts);
	cli_text_fmt(out,
	             "Explore model: %zu files, %zu include edges, %zu hotspots built in %.1f ms; treemap (%zu tiles) in "
	             "%.2f ms\n",
	             explore_counts.files, explore_counts.include_edges, explore_counts.hotspots, explore_ms,
	             explore_counts.tiles, explore_counts.treemap_ms);
	return true;
}

// /index[:<folder>]: the table of the folder, written at once, so a failed step prints nothing on stdout.
static int32_t cli_run_index(const dd_string folder)
{
	cli_arenas_init();
	const dd_arena_mark mark = dd_arena_save(&cli_arena);
	int32_t code = 1;
	dd_string root = {NULL, 0};
	const dd_status status = cli_folder_of(folder, &cli_arena, &root);
	if (status != DD_OK)
	{
		cli_report("/index", "the folder", status);
	}
	else
	{
		cli_text table = {&cli_arena, NULL, 0, 0, false};
		const dd_block* reverse = NULL;
		const bool done = cli_index_table(root, &table, &reverse);
		if (reverse != NULL) rt_block_free(reverse);
		if (done && table.failed)
		{
			cli_report("/index", "the table", DD_NO_MEMORY);
		}
		else if (done)
		{
			cli_write(SYS_STREAM_OUT, dd_string_make(table.p, table.len));
			code = 0;
		}
	}
	dd_arena_restore(&cli_arena, mark);
	return code;
}

// The console modes, as run_console_mode reads the words: the first word that names a mode answers it, and the audit
// reads its folder from the word that names it.
static int32_t cli_run_words(const dd_view_string args)
{
	const rt_cli_audit_options audit = rt_cli_audit_options_of(args);
	for (size_t i = 1; i < args.len; ++i)
	{
		const dd_string word = args.p[i];
		if (cli_starts_with(word, "/audit") || cli_starts_with(word, "--audit"))
		{
			return cli_print_audit(cli_after_colon(word), audit, cli_contains(word, "audit-json"));
		}
		if (cli_icase_equal(word, "/test") || cli_icase_equal(word, "--test")) return cli_run_tests();
		if (cli_icase_equal(word, "/projects") || cli_icase_equal(word, "--projects"))
			return cli_print_projects(dd_string_make(NULL, 0));
		if (cli_icase_equal(word, "/index") || cli_icase_equal(word, "--index"))
			return cli_run_index(dd_string_make(NULL, 0));
		if (cli_starts_with(word, "/index:") || cli_starts_with(word, "--index:"))
			return cli_run_index(cli_after_colon(word));
		if (cli_starts_with(word, "/spell:") || cli_starts_with(word, "--spell:"))
			return cli_print_spell(cli_after_colon(word));
		if (cli_starts_with(word, "/projects:") || cli_starts_with(word, "--projects:"))
			return cli_print_projects(cli_after_colon(word));
	}
	return 0;
}

// ---- The entry points ----

int32_t rt_cli_run(const dd_view_string args)
{
	ui_agent_command_line line;
	ui_agent_command_line_parse(args, &line);
	// A -tool: call is made by libdesktop once the program has started, and it ends the run with its exit code.
	if (line.tool.len != 0 || !cli_has_console_word(args)) return -1;
	cli_arenas_init();
	rt_shell_state* shell = &rt_state()->shell;
	shell->console_mode = true;
	shell->self_test = cli_has_self_test_word(args);
	cli_utf8_ready = false;
	const dd_arena_mark mark = dd_arena_save(&cli_arena);
	const int32_t code = cli_run_words(args);
	dd_arena_restore(&cli_arena, mark);
	shell->console_exit_code = code;
	return code;
}

bool rt_cli_is_agent(const dd_view_string args)
{
	ui_agent_command_line line;
	ui_agent_command_line_parse(args, &line);
	return ui_agent_command_line_wanted(&line);
}

bool rt_cli_path_argument(const dd_view_string args, dd_string* path)
{
	ui_agent_command_line line;
	ui_agent_command_line_parse(args, &line);
	// A -tool: call is answered without a window, and parse_command_line returns before it reads a path.
	if (line.tool.len != 0) return false;
	size_t last = args.len;
	for (size_t i = 1; i < args.len; ++i)
	{
		if (cli_is_path_word(args.p[i])) last = i;
	}
	if (last == args.len) return false;
	cli_arenas_init();
	const dd_arena_mark mark = dd_arena_save(&cli_arena);
	dd_string resolved = {NULL, 0};
	const dd_status status = cli_path_of_word(args.p[last], &cli_arena, &resolved);
	const dd_string copy = status == DD_OK ? dd_arena_string(&cli_path_arena, resolved) : dd_string_make(NULL, 0);
	dd_arena_restore(&cli_arena, mark);
	if (status != DD_OK || copy.p == NULL) return false;
	*path = copy;
	return true;
}

void rt_cli_free(void)
{
	if (!cli_arenas_ready) return;
	dd_arena_free(&cli_arena);
	dd_arena_free(&cli_path_arena);
	cli_arenas_ready = false;
}
