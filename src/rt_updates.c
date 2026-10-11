// This file is part of Rethinkify, a fast, simple code browser.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "rt_updates.h"

#include "rt_app.h"
#include "rt_flow.h"
#include "rt_main.h"
#include "rt_seams.h"

#include "libdesktop/platform.h"
#include "libdesktop/sys/launch.h"
#include "libdesktop/sys/log.h"
#include "libdesktop/sys/time.h"
#include "libdesktop/text/json.h"

#include <stdio.h>
#include <string.h>

static const char release_url[] = "https://api.github.com/repos/ZacWalk/rethinkify/releases/latest";
static const char downloads_url[] = "https://github.com/ZacWalk/rethinkify/releases/latest";

enum
{
	RT_UPDATES_CHUNK = 16 * 1024,
	RT_UPDATES_RESULT_MAGIC = 0x44505552, // RUPD: a release check's outcome
	RT_UPDATES_CRASH_MAGIC = 0x48535243,  // CRSH: the folder and policy a crash send reads
	// The storage a start asks the app data folder into: a path's length, as the platform gives it
	RT_UPDATES_STORAGE = 4096,
	RT_UPDATES_CHECK_BYTES = 64, // the text of Help/LastUpdateCheck
};

// ---- Text ---------------------------------------------------------------------------------------------------------------------

static dd_string empty_text(void)
{
	return dd_string_make(NULL, 0);
}

// text as a copy in arena: an empty text stays empty.
static dd_status copy_text(dd_arena* arena, const dd_string text, dd_string* out)
{
	if (text.len == 0)
	{
		*out = empty_text();
		return DD_OK;
	}
	*out = dd_arena_string(arena, text);
	return out->p != NULL ? DD_OK : DD_NO_MEMORY;
}

// ---- The release check --------------------------------------------------------------------------------------------------

// Three unsigned numbers, with a dot between each pair and no other character (app_updates.cpp's version).
static bool parse_version(dd_string text, uint32_t parts[3])
{
	for (size_t i = 0; i < 3; ++i)
	{
		size_t end = 0;
		while (end < text.len && text.p[end] != '.') ++end;
		const bool dotted = end < text.len;
		if (dotted != (i < 2) || end == 0) return false;
		uint64_t value = 0;
		for (size_t k = 0; k < end; ++k)
		{
			if (text.p[k] < '0' || text.p[k] > '9') return false;
			value = value * 10 + (uint64_t)(text.p[k] - '0');
			if (value > UINT32_MAX) return false;
		}
		parts[i] = (uint32_t)value;
		if (dotted) text = dd_string_make(text.p + end + 1, text.len - end - 1);
	}
	return true;
}

// Whether version a is newer than b, comparing the parts in order.
static bool newer(const uint32_t a[3], const uint32_t b[3])
{
	for (size_t i = 0; i < 3; ++i)
		if (a[i] != b[i]) return a[i] > b[i];
	return false;
}

static dd_status fail(dd_arena* arena, rt_release_check* out, const char* message)
{
	out->kind = RT_RELEASE_FAILED;
	return copy_text(arena, dd_string_cstr(message), &out->error);
}

static bool flag_set(const txt_json* doc, const txt_json_node object, const char* key)
{
	const txt_json_node node = txt_json_find(doc, object, dd_string_cstr(key));
	return node != TXT_JSON_NONE && txt_json_kind_of(doc, node) == TXT_JSON_TRUE;
}

// The outcome of a parsed response: a draft or a prerelease is no release, and the tag, without its leading 'v', is the
// version when it is newer than current.
static dd_status read_document(const txt_json* doc, const dd_string current, dd_arena* arena, rt_release_check* out)
{
	const txt_json_node root = txt_json_root(doc);
	if (txt_json_kind_of(doc, root) != TXT_JSON_OBJECT)
		return fail(arena, out, "GitHub returned an invalid release response.");
	if (flag_set(doc, root, "draft") || flag_set(doc, root, "prerelease")) return DD_OK;

	dd_string available = empty_text();
	const txt_json_node tag = txt_json_find(doc, root, dd_string_cstr("tag_name"));
	if (tag != TXT_JSON_NONE && txt_json_kind_of(doc, tag) == TXT_JSON_STRING) available = txt_json_string(doc, tag);
	if (available.len != 0 && available.p[0] == 'v') available = dd_string_make(available.p + 1, available.len - 1);

	uint32_t newest[3];
	uint32_t installed[3];
	if (!parse_version(available, newest) || !parse_version(current, installed))
		return fail(arena, out, "Could not read the release version.");
	if (!newer(newest, installed)) return DD_OK;
	out->kind = RT_RELEASE_AVAILABLE;
	return copy_text(arena, available, &out->version);
}

dd_status rt_updates_latest_version(const int32_t status, const dd_string body, const dd_string current,
                                    dd_arena* arena, rt_release_check* out)
{
	memset(out, 0, sizeof *out);
	out->kind = RT_RELEASE_NONE;
	out->version = empty_text();
	out->error = empty_text();
	if (status == 404) return DD_OK; // GitHub has no published stable release yet
	if (status == 0) return fail(arena, out, "Could not reach GitHub to check for updates.");
	// GitHub limits the requests of a network that has not signed in, which many people may share
	if (status == 403 || status == 429)
		return fail(arena, out, "GitHub is limiting update checks from this network. Try again later.");
	if (status != 200)
	{
		char message[80];
		(void)snprintf(message, sizeof message, "GitHub update check returned HTTP %d.", (int)status);
		return fail(arena, out, message);
	}

	dd_arena scratch;
	dd_arena_init_growable(&scratch, rt_alloc(), RT_UPDATES_CHUNK);
	const txt_json* doc = NULL;
	dd_error error;
	memset(&error, 0, sizeof error);
	dd_status result;
	if (rt_json_parse(body, &scratch, &doc, &error) != DD_OK || doc == NULL)
		result = fail(arena, out, "GitHub returned an invalid release response.");
	else result = read_document(doc, current, arena, out);
	if (doc != NULL) rt_json_free(doc);
	dd_arena_free(&scratch);
	return result;
}

dd_status rt_updates_read_release(const dd_string url, const dd_string current, dd_arena* arena, rt_release_check* out)
{
	dd_arena scratch;
	dd_arena_init_growable(&scratch, rt_alloc(), RT_UPDATES_CHUNK);
	int32_t status = 0;
	dd_string body = empty_text();
	const rt_seams* seams = rt_seams_get();
	if (seams->fetch_text(seams->ctx, url, &rt_state()->jobs.stopping, &scratch, &status, &body, NULL) != DD_OK)
		status = 0;
	const dd_status result = rt_updates_latest_version(status, body, current, arena, out);
	dd_arena_free(&scratch);
	return result;
}

// The outcome as a packed block: its kind, and its version or its error.
typedef struct release_result
{
	dd_block block;
	uint32_t kind;
	uint32_t reserved;
	dd_ref version;
	dd_ref error;
} release_result;

static void layout_result(dd_packer* p, const void* draft)
{
	const rt_release_check* check = draft;
	const dd_ref head = dd_pack_space(p, sizeof(release_result), _Alignof(release_result));
	const dd_ref version = dd_pack_string(p, check->version);
	const dd_ref error = dd_pack_string(p, check->error);
	release_result* hdr = dd_packer_at(p, head);
	if (hdr != NULL)
	{
		hdr->kind = (uint32_t)check->kind;
		hdr->version = version;
		hdr->error = error;
	}
}

// RT_JOB_UPDATES: reads the release page on the worker and delivers its outcome. The worker reads nothing of the UI.
static void release_work(void* ctx, const rt_ticket ticket)
{
	(void)ctx;
	dd_arena arena;
	dd_arena_init_growable(&arena, rt_alloc(), RT_UPDATES_CHUNK);
	rt_release_check check;
	memset(&check, 0, sizeof check);
	const dd_status status = rt_updates_read_release(dd_string_cstr(release_url), dd_string_cstr(RETHINKIFY_VERSION),
	                                                 &arena, &check);
	const dd_block* result = NULL;
	if (status == DD_OK) result = rt_pack(layout_result, &check, (uint32_t)RT_UPDATES_RESULT_MAGIC, 1);
	dd_arena_free(&arena);
	rt_job_deliver(&rt_state()->jobs, ticket, result);
}

// ---- The state -----------------------------------------------------------------------------------------------------------

// Replaces the message the question shows with a copy of text.
static void set_message(const dd_string text)
{
	rt_updates_state* us = &rt_state()->updates;
	dd_arena_free(&us->messages);
	dd_arena_init_growable(&us->messages, rt_alloc(), RT_UPDATES_CHUNK);
	us->message = empty_text();
	(void)copy_text(&us->messages, text, &us->message);
}

// Replaces the version offered with a copy of version; empty for none.
static void set_available(const dd_string version)
{
	rt_updates_state* us = &rt_state()->updates;
	dd_arena_free(&us->text);
	dd_arena_init_growable(&us->text, rt_alloc(), RT_UPDATES_CHUNK);
	us->available = empty_text();
	(void)copy_text(&us->text, version, &us->available);
}

dd_status rt_updates_check_now(const bool manual)
{
	rt_app* app = rt_state();
	rt_updates_state* us = &app->updates;
	if (us->checking)
	{
		us->manual |= manual;
		return DD_OK;
	}
	const rt_ticket ticket = rt_job_begin(&app->jobs, RT_JOB_UPDATES);
	const dd_status status = rt_job_run(&app->jobs, ticket, release_work, NULL);
	if (status != DD_OK)
	{
		if (manual) set_message(dd_string_cstr("Could not start the Rethinkify update check."));
		sys_log_write(pf_log(), SYS_LOG_MESSAGE, dd_string_cstr("update check"), dd_status_name(status));
		rt_flow_invalidate(RT_INVALID_STATUS);
		return status;
	}
	us->checking = true;
	us->manual = manual;
	rt_flow_invalidate(RT_INVALID_STATUS);
	return DD_OK;
}

// Today, in days since 1601-01-01 UTC.
static uint32_t today(void)
{
	return (uint32_t)(sys_utc_now() / (INT64_C(86400) * 10000000));
}

// Keeps the answer of a check, and saves it at once, so that a start later today neither asks again nor loses the offer.
static void remember_check(const dd_string version)
{
	sys_settings* ini = rt_state()->ini;
	if (ini == NULL) return;
	sys_settings_begin(ini);
	const bool set = rt_settings_save_update_check(ini, today(), version);
	dd_error error = {0};
	const dd_status status = sys_settings_commit(ini, &error);
	if (!set || status != DD_OK)
		sys_log_write(pf_log(), SYS_LOG_MESSAGE, dd_string_cstr("Save LastUpdateCheck"),
		              dd_status_name(set ? status : DD_IO));
}

dd_status rt_updates_startup(bool agent)
{
	const rt_app* app = rt_state();
	if (agent || app->shell.self_test) return DD_OK;
	uint8_t storage[RT_UPDATES_CHECK_BYTES];
	uint32_t day = 0;
	dd_string version = empty_text();
	if (app->ini != NULL &&
	    rt_settings_read_update_check(app->ini, dd_slice_u8_make(storage, sizeof storage), &day, &version) &&
	    day == today())
	{
		uint32_t found[3];
		uint32_t installed[3];
		if (parse_version(version, found) && parse_version(dd_string_cstr(RETHINKIFY_VERSION), installed) &&
		    newer(found, installed))
		{
			set_available(version);
			rt_flow_invalidate(RT_INVALID_TITLE);
		}
		return DD_OK;
	}
	return rt_updates_check_now(false);
}

void rt_updates_job_done(const rt_ticket ticket, const dd_block* result)
{
	rt_app* app = rt_state();
	rt_updates_state* us = &app->updates;
	if (!rt_job_is_current(&app->jobs, ticket))
	{
		rt_block_free(result);
		return;
	}
	us->checking = false;
	const bool manual = us->manual;
	us->manual = false;
	if (result == NULL)
	{
		const dd_string problem = dd_string_cstr("Could not get the Rethinkify update check result.");
		if (manual) set_message(problem);
		sys_log_write(pf_log(), SYS_LOG_MESSAGE, dd_string_cstr("update check"), problem);
		rt_flow_invalidate(RT_INVALID_STATUS);
		return;
	}

	const release_result* header = (const release_result*)result;
	const dd_string version = dd_block_string(result, header->version);
	const dd_string error = dd_block_string(result, header->error);
	char text[320];
	dd_string message = empty_text();
	us->offering = false;
	switch ((rt_release_kind)header->kind)
	{
	case RT_RELEASE_AVAILABLE:
		set_available(version);
		remember_check(version);
		if (manual)
		{
			(void)snprintf(text, sizeof text, "Rethinkify %.*s is available. Use the lightbulb to open downloads.",
			               (int)version.len, version.len != 0 ? (const char*)version.p : "");
			message = dd_string_make((const uint8_t*)text, strlen(text));
			us->offering = true;
		}
		break;
	case RT_RELEASE_NONE:
		set_available(empty_text());
		remember_check(empty_text());
		if (manual) message = dd_string_cstr("No newer Rethinkify release is available.");
		break;
	case RT_RELEASE_FAILED:
	default:
		// The offer stays as it was: a failed check says nothing of it
		if (manual) message = error;
		else sys_log_write(pf_log(), SYS_LOG_MESSAGE, dd_string_cstr("update check"), error);
		break;
	}
	if (message.len != 0) set_message(message);
	rt_block_free(result);
	rt_flow_invalidate(RT_INVALID_TITLE | RT_INVALID_STATUS);
}

dd_string rt_updates_message(void)
{
	return rt_state()->updates.message;
}

void rt_updates_message_done(void)
{
	rt_updates_state* us = &rt_state()->updates;
	dd_arena_free(&us->messages);
	us->message = empty_text();
	us->offering = false;
	us->asked = false;
}

dd_string rt_updates_available_version(void)
{
	return rt_state()->updates.available;
}

dd_status rt_updates_open_downloads(void)
{
	dd_error error;
	memset(&error, 0, sizeof error);
	const dd_status status = sys_open_url(dd_string_cstr(downloads_url), &error);
	if (status != DD_OK)
	{
		rt_state()->updates.offering = false;
		set_message(dd_string_cstr("Could not open the Rethinkify downloads page."));
	}
	return status;
}

// ---- The question --------------------------------------------------------------------------------------------------------

// The answer to the question: Download opens the release page; any other answer, or a close, only clears the message.
static void on_answer(void* ctx, rt_answer answer)
{
	(void)ctx;
	const bool download = rt_state()->updates.offering && answer == RT_ANSWER_YES;
	rt_updates_message_done();
	if (download) (void)rt_updates_open_downloads();
}

void rt_updates_show(void)
{
	rt_updates_state* us = &rt_state()->updates;
	if (us->message.len == 0 || us->asked || rt_main_question_open()) return;
	us->asked = rt_main_ask(us->message, us->offering ? RT_ASK_DOWNLOAD_LATER : RT_ASK_OK, on_answer, NULL);
}

// The policy a run sends its reports under: a self-test run reports nothing, and the Help setting decides the rest, as C++'s
// reports_crashes and send_crash_reports_left give it.
static web_crash_policy crash_policy(void)
{
	web_crash_policy policy;
	memset(&policy, 0, sizeof policy);
	policy.run_may_report = !rt_state()->shell.self_test;
	policy.user_allows = rt_state()->settings.send_crash_reports;
	return policy;
}

static void crash_log(void* ctx, dd_string line)
{
	(void)ctx;
	sys_log_write(pf_log(), SYS_LOG_MESSAGE, dd_string_cstr("crash reports"), line);
}

dd_status rt_crash_send_pending(const dd_string folder, const dd_string stem, web_crash_policy policy,
                                const web_crash_transport* transport, size_t* sent, dd_error* error)
{
	if (sent != NULL) *sent = 0;
	dd_arena arena;
	dd_arena_init_growable(&arena, rt_alloc(), RT_UPDATES_CHUNK);
	web_crash_reports reports;
	memset(&reports, 0, sizeof reports);
	dd_status status = web_crash_read_pending(folder, stem, &arena, rt_alloc(), &reports, error);
	if (status == DD_OK && reports.len != 0)
	{
		if (transport == NULL) policy.online = policy.run_may_report && policy.user_allows && web_is_online();
		web_crash_destination to;
		memset(&to, 0, sizeof to);
		to.host = dd_string_cstr("diffractor.com");
		to.product = dd_string_cstr("Rethinkify");
		to.release_field = dd_string_cstr("diffractor");
		to.log.write = crash_log;
		to.app_stem = stem;
		to.alloc = rt_alloc();
		to.cancel = &rt_state()->jobs.stopping;
		if (transport != NULL) to.transport = *transport;
		status = web_crash_send(&reports, &policy, &to, sent, error);
	}
	web_crash_reports_free(&reports);
	dd_arena_free(&arena);
	return status;
}

// What RT_JOB_CRASH reads: a copy of the data folder and the policy, packed on the UI thread.
typedef struct crash_input
{
	dd_block block;
	uint32_t run_may_report;
	uint32_t user_allows;
	dd_ref folder;
} crash_input;

typedef struct crash_draft
{
	dd_string folder;
	web_crash_policy policy;
} crash_draft;

static void layout_crash(dd_packer* p, const void* draft)
{
	const crash_draft* d = draft;
	const dd_ref head = dd_pack_space(p, sizeof(crash_input), _Alignof(crash_input));
	const dd_ref folder = dd_pack_string(p, d->folder);
	crash_input* hdr = dd_packer_at(p, head);
	if (hdr != NULL)
	{
		hdr->run_may_report = d->policy.run_may_report ? 1u : 0u;
		hdr->user_allows = d->policy.user_allows ? 1u : 0u;
		hdr->folder = folder;
	}
}

// RT_JOB_CRASH: sends the reports in its input's folder. It reads nothing of the UI, and delivers no result.
static void crash_work(void* ctx, const rt_ticket ticket)
{
	const rt_input* input = ctx;
	const crash_input* in = (const crash_input*)input->block;
	web_crash_policy policy;
	memset(&policy, 0, sizeof policy);
	policy.run_may_report = in->run_may_report != 0;
	policy.user_allows = in->user_allows != 0;
	size_t sent = 0;
	dd_error error;
	memset(&error, 0, sizeof error);
	const dd_status status = rt_crash_send_pending(dd_block_string(input->block, in->folder),
	                                               dd_string_cstr("rethinkify"), policy, NULL, &sent, &error);
	if (status != DD_OK) crash_log(NULL, dd_status_name(status));
	rt_job_deliver(&rt_state()->jobs, ticket, NULL);
}

dd_status rt_crash_send_in(const dd_string folder, const web_crash_policy policy)
{
	rt_app* app = rt_state();
	rt_input* input = &app->updates.crash_input;
	if (!rt_input_is_free(input)) return DD_LIMIT;
	const crash_draft draft = {folder, policy};
	const dd_block* block = rt_pack(layout_crash, &draft, (uint32_t)RT_UPDATES_CRASH_MAGIC, 1);
	if (block == NULL) return DD_NO_MEMORY;
	rt_input_init(input, block);
	const rt_ticket ticket = rt_job_begin(&app->jobs, RT_JOB_CRASH);
	const dd_status status = rt_job_run_input(&app->jobs, ticket, input, crash_work, input);
	// A refused run sends nothing: the reports stay in the folder for the next start
	if (status != DD_OK) rt_input_release(input);
	return status;
}

// The start sends the reports the earlier runs left on a job, so that the start does not wait for the network; at exit
// rt_jobs_stop drops a send still waiting and cancels one in flight, whose reports are kept for the next start
dd_status rt_crash_start(void)
{
	uint8_t storage[RT_UPDATES_STORAGE];
	dd_string folder = empty_text();
	const dd_status status = pf_app_data_folder(dd_slice_u8_make(storage, sizeof storage), &folder);
	if (status != DD_OK) return status;
	return rt_crash_send_in(folder, crash_policy());
}

void rt_crash_job_done(const rt_ticket ticket, const dd_block* result)
{
	(void)ticket;
	rt_block_free(result);
}
