// This file is part of Rethinkify, a fast, simple code browser.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// The release check's cases: the fields latest_version reads, as app_updates.cpp reads them, and one fetch through the
// web layer's data: URL, which needs no network.

#include "rt_updates.h"

#include "rt_app.h"
#include "rt_main.h"
#include "rt_seams.h"
#include "rt_test_support.h"
#include "rt_ui.h"

#include "libdesktop/sys/path.h"
#include "libdesktop/sys/thread.h"
#include "libdesktop/sys/transfer.h"
#include "libdesktop/web/client.h"

#include <string.h>

typedef struct post_count
{
	size_t posts;
	bool version;
	bool cancellable;
} post_count;

static int32_t counting_post(void* ctx, const web_request* request)
{
	post_count* count = ctx;
	++count->posts;
	count->cancellable = request->cancel == &rt_state()->jobs.stopping;
	static const char field[] = "name=\"diffractor\"\r\nContent-Type: text/plain; charset=\"utf-8\"\r\n\r\n1.2.3\r\n";
	for (size_t i = 0; i + sizeof field - 1 <= request->body.len; ++i)
	{
		if (memcmp(request->body.p + i, field, sizeof field - 1) == 0)
		{
			count->version = true;
			break;
		}
	}
	return count->posts == 1 ? 429 : 200;
}

static void should_retry_a_report_with_the_crashed_release(rt_test_run* run)
{
	dd_string folder = {0};
	dd_string path = {0};
	const dd_string stem = dd_string_cstr("rethinkify");
	const dd_string text = dd_string_cstr("libdesktop crash report 1\napplication: rethinkify\nthread: 77\n"
	                                      "-- text 27\nRelease: 1.2.3\nReports: yes\n-- end\n");
	const bool made = rt_test_file(run, dd_string_cstr("retry"), &folder) &&
	                  sys_dir_create_chain(folder, NULL) == DD_OK &&
	                  rt_test_file(run, dd_string_cstr("retry/rethinkify-crash-1.txt"), &path) &&
	                  rt_test_write_file(run, path, dd_string_bytes(text));
	rt_test_expect_true(run, made, dd_string_cstr("private pending report"));
	if (!made) return;
	post_count counts = {0};
	const web_crash_transport transport = {&counts, counting_post};
	web_crash_policy policy = {true, true, true};
	size_t sent = 0;
	sys_file_info info;
	rt_test_expect_true(run,
	                    rt_crash_send_pending(folder, stem, policy, &transport, &sent, NULL) == DD_OK && sent == 0 &&
	                        counts.posts == 1 && counts.version && counts.cancellable &&
	                        sys_path_info(path, &info, NULL) == DD_OK,
	                    dd_string_cstr(
							"the site gets the crashed release, closing cancels the post, and 429 leaves the report"));
	rt_test_expect_true(run,
	                    rt_crash_send_pending(folder, stem, policy, &transport, &sent, NULL) == DD_OK && sent == 1 &&
	                        counts.posts == 2 && sys_path_info(path, &info, NULL) == DD_NOT_FOUND,
	                    dd_string_cstr("the next start sends and removes the report"));
	policy.user_allows = false;
	rt_test_expect_true(run,
	                    rt_test_write_file(run, path, dd_string_bytes(text)) &&
	                        rt_crash_send_pending(folder, stem, policy, &transport, &sent, NULL) == DD_OK &&
	                        sent == 0 && counts.posts == 2 && sys_path_info(path, &info, NULL) == DD_NOT_FOUND,
	                    dd_string_cstr("opt-out removes the report without a post"));
}

static void should_retry_a_report_with_the_crashed_release_case(dd_test* t)
{
	rt_test_case(t, should_retry_a_report_with_the_crashed_release);
}

static void should_send_nothing_when_the_folder_holds_no_report(rt_test_run* run)
{
	dd_string folder = ld_string_make(NULL, 0);
	bool ok = rt_test_file(run, dd_string_cstr("crash-folder"), &folder);
	dd_error error;
	memset(&error, 0, sizeof error);
	ok = ok && sys_dir_create_chain(folder, &error) == DD_OK;
	rt_test_expect_true(run, ok, dd_string_cstr("the folder is made"));
	post_count counts;
	memset(&counts, 0, sizeof counts);
	const web_crash_transport transport = {&counts, counting_post};
	const web_crash_policy policy = {true, true, true};
	size_t sent = 99;
	memset(&error, 0, sizeof error);
	rt_test_expect_true(run,
	                    rt_crash_send_pending(folder, dd_string_cstr("rethinkify"), policy, &transport, &sent,
	                                          &error) == DD_OK,
	                    dd_string_cstr("a folder with no report is not an error"));
	rt_test_expect_equal_size(run, 0, sent, dd_string_cstr("nothing is sent"));
	rt_test_expect_equal_size(run, 0, counts.posts, dd_string_cstr("no request reaches the transport"));
}

static void expect_release(rt_test_run* run, const int32_t status, const char* body, const char* current,
                           const rt_release_kind kind, const char* text)
{
	dd_arena* arena = rt_test_arena(run);
	rt_release_check check;
	const dd_status st = rt_updates_latest_version(status, dd_string_cstr(body), dd_string_cstr(current), arena,
	                                               &check);
	rt_test_expect_true(run, st == DD_OK, dd_string_cstr("the check answers"));
	rt_test_expect_equal_size(run, (size_t)kind, (size_t)check.kind,
	                          dd_string_cstr("the outcome is of the right kind"));
	if (kind == RT_RELEASE_AVAILABLE)
	{
		rt_test_expect_equal_string(run, dd_string_cstr(text), check.version, dd_string_cstr("the version offered"));
	}
	if (kind == RT_RELEASE_FAILED)
	{
		rt_test_expect_equal_string(run, dd_string_cstr(text), check.error, dd_string_cstr("the message"));
	}
}

static void should_read_the_release_as_the_release_check_does(rt_test_run* run)
{
	expect_release(run, 404, "", "1.1.0", RT_RELEASE_NONE, "");
	expect_release(run, 0, "", "1.1.0", RT_RELEASE_FAILED, "Could not reach GitHub to check for updates.");
	expect_release(run, 500, "{}", "1.1.0", RT_RELEASE_FAILED, "GitHub update check returned HTTP 500.");
	expect_release(run, 403, "{}", "1.1.0", RT_RELEASE_FAILED,
	               "GitHub is limiting update checks from this network. Try again later.");
	expect_release(run, 429, "{}", "1.1.0", RT_RELEASE_FAILED,
	               "GitHub is limiting update checks from this network. Try again later.");
	expect_release(run, 200, "not json", "1.1.0", RT_RELEASE_FAILED, "GitHub returned an invalid release response.");
	expect_release(run, 200, "[1]", "1.1.0", RT_RELEASE_FAILED, "GitHub returned an invalid release response.");
	expect_release(run, 200, "{\"tag_name\":\"v1.2.0\",\"draft\":true}", "1.1.0", RT_RELEASE_NONE, "");
	expect_release(run, 200, "{\"tag_name\":\"v1.2.0\",\"prerelease\":true}", "1.1.0", RT_RELEASE_NONE, "");
	expect_release(run, 200, "{\"tag_name\":\"v1.2.0\"}", "1.1.0", RT_RELEASE_AVAILABLE, "1.2.0");
	expect_release(run, 200, "{\"tag_name\":\"v1.1.0\"}", "1.1.0", RT_RELEASE_NONE, "");
	expect_release(run, 200, "{\"tag_name\":\"1.10.0\"}", "1.9.0", RT_RELEASE_AVAILABLE, "1.10.0");
	expect_release(run, 200, "{\"tag_name\":\"1.2\"}", "1.1.0", RT_RELEASE_FAILED,
	               "Could not read the release version.");
}

static void should_read_a_release_through_the_web_layer(rt_test_run* run)
{
	dd_arena* arena = rt_test_arena(run);
	rt_release_check check;
	const dd_status st = rt_updates_read_release(
		dd_string_cstr("data:application/json,{\"tag_name\":\"v9.9.9\",\"draft\":false,\"prerelease\":false}"),
		dd_string_cstr("1.1.0"), arena, &check);
	rt_test_expect_true(run, st == DD_OK, dd_string_cstr("the release is read"));
	rt_test_expect_equal_size(run, RT_RELEASE_AVAILABLE, (size_t)check.kind,
	                          dd_string_cstr("a newer release is offered"));
	rt_test_expect_equal_string(run, dd_string_cstr("9.9.9"), check.version,
	                            dd_string_cstr("its version, without the v"));

	rt_test_expect_true(run,
	                    rt_updates_read_release(dd_string_cstr("ftp://example.invalid/latest"), dd_string_cstr("1.1.0"),
	                                            arena, &check) == DD_OK,
	                    dd_string_cstr("a failure is an outcome, not a status"));
	rt_test_expect_equal_size(run, RT_RELEASE_FAILED, (size_t)check.kind, dd_string_cstr("the check failed"));
}

typedef struct update_fixture
{
	sys_event delivered;
	dd_string body;
	int32_t status;
	size_t requests;
	bool latest_url;
	bool cancellable;
} update_fixture;

static dd_status fetch_release(void* ctx, dd_string url, const sys_cancel* cancel, dd_arena* arena, int32_t* status,
                               dd_string* body, dd_error* error)
{
	(void)error;
	update_fixture* f = ctx;
	++f->requests;
	f->cancellable = cancel == &rt_state()->jobs.stopping && !sys_cancel_requested(cancel);
	f->latest_url = dd_string_eq(url,
	                             dd_string_cstr("https://api.github.com/repos/ZacWalk/rethinkify/releases/latest"));
	*status = f->status;
	*body = dd_arena_string(arena, f->body);
	return body->p != NULL ? DD_OK : DD_NO_MEMORY;
}

static dd_status release_post(void* ctx, uint64_t token, int64_t value)
{
	if (token == RT_POST_JOB_DONE && value == RT_JOB_UPDATES) sys_event_set(&((update_fixture*)ctx)->delivered);
	return DD_OK;
}

static bool finish_check(rt_test_run* run, update_fixture* f)
{
	const bool arrived = sys_event_wait(&f->delivered, 5000) == DD_OK;
	rt_test_expect_true(run, arrived, dd_string_cstr("the worker posts an update result"));
	if (arrived) rt_on_job_done(RT_JOB_UPDATES);
	sys_event_reset(&f->delivered);
	return arrived;
}

static void should_offer_a_new_release_from_the_startup_job(rt_test_run* run)
{
	rt_app* app = rt_state();
	update_fixture f = {.body = DD_STR("{\"tag_name\":\"v99.10.2\",\"draft\":false,\"prerelease\":false}"),
	                    .status = 200};
	if (sys_event_init(&f.delivered, false, false, NULL) != DD_OK)
	{
		rt_test_expect_true(run, false, dd_string_cstr("the delivery event starts"));
		return;
	}
	const rt_seams saved = *rt_seams_get();
	rt_seams seams = saved;
	seams.ctx = &f;
	seams.fetch_text = fetch_release;
	seams.post = release_post;
	rt_seams_set(&seams);
	const bool self_test = app->shell.self_test;
	const bool started = rt_jobs_start(&app->jobs, 2, NULL) == DD_OK;
	rt_test_expect_true(run, started, dd_string_cstr("the scheduler starts"));
	if (started)
	{
		app->shell.self_test = true;
		rt_test_expect_true(run, rt_updates_startup(false) == DD_OK && !app->updates.checking,
		                    dd_string_cstr("self-test startup does not schedule a check"));
		app->shell.self_test = false;
		rt_test_expect_true(run, rt_updates_startup(true) == DD_OK && !app->updates.checking,
		                    dd_string_cstr("agent startup does not schedule a check"));

		rt_test_expect_true(run, rt_updates_startup(false) == DD_OK && app->updates.checking,
		                    dd_string_cstr("desktop startup queues a check"));
		if (finish_check(run, &f))
		{
			rt_test_expect_true(run, f.latest_url && f.requests == 1,
			                    dd_string_cstr("one request goes to GitHub's latest stable endpoint"));
			rt_test_expect_equal_string(run, dd_string_cstr("99.10.2"), rt_updates_available_version(),
			                            dd_string_cstr("the new version enables the downloads lightbulb"));
			rt_test_expect_true(run, rt_updates_message().len == 0,
			                    dd_string_cstr("startup does not interrupt the user with a dialog"));

			f.status = 503;
			rt_test_expect_true(run, rt_updates_check_now(false) == DD_OK && rt_updates_check_now(true) == DD_OK,
			                    dd_string_cstr("a manual request joins the in-flight check"));
			if (finish_check(run, &f))
			{
				rt_test_expect_equal_size(run, 2, f.requests, dd_string_cstr("no duplicate HTTP request"));
				rt_test_expect_equal_string(run, dd_string_cstr("GitHub update check returned HTTP 503."),
				                            rt_updates_message(),
				                            dd_string_cstr("the manual request hears the failure"));
				rt_test_expect_equal_string(run, dd_string_cstr("99.10.2"), rt_updates_available_version(),
				                            dd_string_cstr("a failed check preserves the last known offer"));
			}
		}
		rt_jobs_stop(&app->jobs);
		rt_test_expect_true(run, f.cancellable,
		                    dd_string_cstr("the fetch is given the token that stopping the jobs cancels"));
	}
	app->shell.self_test = self_test;
	rt_updates_message_done();
	dd_arena_free(&app->updates.text);
	app->updates = (rt_updates_state){0};
	rt_seams_set(&saved);
	sys_event_destroy(&f.delivered);
}

// What the next start finds: an updates state with nothing offered.
static void forget_the_offer(rt_app* app)
{
	dd_arena_free(&app->updates.text);
	app->updates = (rt_updates_state){0};
}

static void should_ask_once_a_day_and_keep_the_offer(rt_test_run* run)
{
	rt_app* app = rt_state();
	const sys_settings_config config = {.max_entries = 64, .max_bytes = 4096};
	const dd_slice_u8 storage = dd_arena_bytes(rt_test_arena(run), sys_settings_size(&config));
	sys_settings* ini = NULL;
	if (!rt_test_expect_true(run, sys_settings_open_overlay(storage, &config, NULL, &ini) == DD_OK,
	                         dd_string_cstr("private settings")))
		return;
	update_fixture f = {.status = 503};
	if (sys_event_init(&f.delivered, false, false, NULL) != DD_OK)
	{
		rt_test_expect_true(run, false, dd_string_cstr("the delivery event starts"));
		return;
	}
	const rt_seams saved = *rt_seams_get();
	rt_seams seams = saved;
	seams.ctx = &f;
	seams.fetch_text = fetch_release;
	seams.post = release_post;
	rt_seams_set(&seams);
	sys_settings* const original = app->ini;
	const bool self_test = app->shell.self_test;
	app->ini = ini;
	app->shell.self_test = false;
	const bool started = rt_jobs_start(&app->jobs, 2, NULL) == DD_OK;
	rt_test_expect_true(run, started, dd_string_cstr("the scheduler starts"));
	if (started)
	{
		uint8_t text[64];
		const dd_slice_u8 room = dd_slice_u8_make(text, sizeof text);
		uint32_t day = 0;
		dd_string version = {0};
		(void)rt_updates_startup(false);
		(void)finish_check(run, &f);
		rt_test_expect_true(run, !rt_settings_read_update_check(ini, room, &day, &version),
		                    dd_string_cstr("a check with no answer is not remembered"));

		f.status = 200;
		f.body = dd_string_cstr("{\"tag_name\":\"v99.10.2\"}");
		(void)rt_updates_startup(false);
		(void)finish_check(run, &f);
		rt_test_expect_equal_size(run, 2, f.requests, dd_string_cstr("the start after a failure asks again"));

		forget_the_offer(app);
		rt_test_expect_true(run, rt_updates_startup(false) == DD_OK && !app->updates.checking && f.requests == 2,
		                    dd_string_cstr("a second start that day does not ask"));
		rt_test_expect_equal_string(run, dd_string_cstr("99.10.2"), rt_updates_available_version(),
		                            dd_string_cstr("and still offers the version found"));

		forget_the_offer(app);
		rt_test_expect_true(run, rt_settings_read_update_check(ini, room, &day, &version),
		                    dd_string_cstr("the check is in the store"));
		rt_settings_save_update_check(ini, day, dd_string_cstr("0.0.1"));
		(void)rt_updates_startup(false);
		rt_test_expect_true(run, !app->updates.checking && rt_updates_available_version().len == 0,
		                    dd_string_cstr("a version since installed is not offered"));

		rt_settings_save_update_check(ini, day - 1, dd_string_cstr("99.10.2"));
		f.body = dd_string_cstr("{\"tag_name\":\"v0.0.1\"}");
		(void)rt_updates_startup(false);
		rt_test_expect_true(run, app->updates.checking, dd_string_cstr("the next day asks again"));
		(void)finish_check(run, &f);
		rt_test_expect_true(run,
		                    rt_settings_read_update_check(ini, room, &day, &version) && version.len == 0 &&
		                        rt_updates_available_version().len == 0,
		                    dd_string_cstr("no newer release clears the offer"));

		sys_settings_set_text(ini, dd_string_cstr("Help"), dd_string_cstr("LastUpdateCheck"), dd_string_cstr("soon"));
		(void)rt_updates_startup(false);
		rt_test_expect_true(run, app->updates.checking, dd_string_cstr("a value that is no day is no check"));
		(void)finish_check(run, &f);
		rt_jobs_stop(&app->jobs);
	}
	app->ini = original;
	app->shell.self_test = self_test;
	rt_updates_message_done();
	forget_the_offer(app);
	rt_seams_set(&saved);
	sys_event_destroy(&f.delivered);
}

static void should_ask_once_a_day_and_keep_the_offer_case(dd_test* t)
{
	rt_test_case(t, should_ask_once_a_day_and_keep_the_offer);
}

static void should_read_the_release_as_the_release_check_does_case(dd_test* t)
{
	rt_test_case(t, should_read_the_release_as_the_release_check_does);
}

static void should_read_a_release_through_the_web_layer_case(dd_test* t)
{
	rt_test_case(t, should_read_a_release_through_the_web_layer);
}

static void should_send_nothing_when_the_folder_holds_no_report_case(dd_test* t)
{
	rt_test_case(t, should_send_nothing_when_the_folder_holds_no_report);
}

static void should_offer_a_new_release_from_the_startup_job_case(dd_test* t)
{
	rt_test_case(t, should_offer_a_new_release_from_the_startup_job);
}

static dd_status crash_post(void* ctx, uint64_t token, int64_t value)
{
	if (token == RT_POST_JOB_DONE && value == RT_JOB_CRASH) sys_event_set((sys_event*)ctx);
	return DD_OK;
}

// The start's send is a job of the scheduler, not a thread of its own: a report that is no report is removed on the
// worker, which reaches no network, and the send's input is given back when the UI takes its end.
static void should_send_the_crash_reports_on_a_job(rt_test_run* run)
{
	rt_app* app = rt_state();
	dd_string folder = ld_string_make(NULL, 0);
	dd_string report = ld_string_make(NULL, 0);
	dd_error error;
	memset(&error, 0, sizeof error);
	bool ok = rt_test_file(run, dd_string_cstr("crash-job"), &folder) &&
	          sys_dir_create_chain(folder, &error) == DD_OK &&
	          rt_test_file(run, dd_string_cstr("crash-job/rethinkify-crash-1.txt"), &report) &&
	          rt_test_write_file(run, report, ld_view_u8_make((const uint8_t*)"not a crash report\n", 19));
	rt_test_expect_true(run, ok, dd_string_cstr("the folder and its report are made"));
	if (!ok) return;
	const web_crash_policy policy = {false, false, false};

	rt_test_expect_true(run, rt_crash_send_in(folder, policy) == DD_INVALID_ARGUMENT,
	                    dd_string_cstr("no send starts before the scheduler"));
	rt_test_expect_true(run, rt_input_is_free(&app->updates.crash_input) && !rt_job_running(&app->jobs, RT_JOB_CRASH),
	                    dd_string_cstr("a refused send gives its input back"));

	sys_event delivered;
	if (sys_event_init(&delivered, false, false, NULL) != DD_OK)
	{
		rt_test_expect_true(run, false, dd_string_cstr("the delivery event starts"));
		return;
	}
	const rt_seams saved = *rt_seams_get();
	rt_seams seams = saved;
	seams.ctx = &delivered;
	seams.post = crash_post;
	rt_seams_set(&seams);
	const bool started = rt_jobs_start(&app->jobs, 2, NULL) == DD_OK;
	rt_test_expect_true(run, started, dd_string_cstr("the scheduler starts"));
	if (started)
	{
		rt_test_expect_true(run, rt_crash_send_in(folder, policy) == DD_OK && rt_job_running(&app->jobs, RT_JOB_CRASH),
		                    dd_string_cstr("the send starts as a job"));
		rt_test_expect_true(run, rt_crash_send_in(folder, policy) == DD_LIMIT,
		                    dd_string_cstr("a second send waits for the first to be taken"));
		const bool arrived = sys_event_wait(&delivered, 5000) == DD_OK;
		rt_test_expect_true(run, arrived, dd_string_cstr("the worker posts the send's end"));
		if (arrived)
		{
			rt_on_job_done(RT_JOB_CRASH);
			sys_file_info info;
			rt_test_expect_true(run, sys_path_info(report, &info, NULL) != DD_OK,
			                    dd_string_cstr("the report that is no report is removed"));
			rt_test_expect_true(run,
			                    rt_input_is_free(&app->updates.crash_input) &&
			                        !rt_job_running(&app->jobs, RT_JOB_CRASH),
			                    dd_string_cstr("the UI takes the send's end and gives its input back"));
		}
		rt_jobs_stop(&app->jobs);
	}
	rt_test_expect_true(run, rt_input_is_free(&app->updates.crash_input), dd_string_cstr("no input outlives the stop"));
	app->updates = (rt_updates_state){0};
	rt_seams_set(&saved);
	sys_event_destroy(&delivered);
}

static void should_send_the_crash_reports_on_a_job_case(dd_test* t)
{
	rt_test_case(t, should_send_the_crash_reports_on_a_job);
}

static const dd_test_case cases[] = {
	{"should_retry_a_report_with_the_crashed_release", should_retry_a_report_with_the_crashed_release_case},
	{"should_read_the_release_as_the_release_check_does", should_read_the_release_as_the_release_check_does_case},
	{"should_read_a_release_through_the_web_layer", should_read_a_release_through_the_web_layer_case},
	{"should_send_nothing_when_the_folder_holds_no_report", should_send_nothing_when_the_folder_holds_no_report_case},
	{"should_offer_a_new_release_from_the_startup_job", should_offer_a_new_release_from_the_startup_job_case},
	{"should_ask_once_a_day_and_keep_the_offer", should_ask_once_a_day_and_keep_the_offer_case},
	{"should_send_the_crash_reports_on_a_job", should_send_the_crash_reports_on_a_job_case},
};

const dd_test_suite rt_updates_suite = {"updates", cases, sizeof cases / sizeof cases[0]};
