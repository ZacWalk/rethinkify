// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// The CMake cases of tests.cpp: presets, conditions, vendor hostOS, user presets, bare CMakeLists.txt fallback,
// File API queries and replies, compile_commands.json includes and #include directives.

#include "rt_cmake.h"

#include "rt_test_support.h"

#include "rt_path.h"

#include "libdesktop/sys/transfer.h"

#include <stdio.h>
#include <string.h>

static dd_string text(const char* s)
{
	return dd_string_cstr(s);
}

static bool contains_text(const dd_string haystack, const dd_string needle)
{
	if (needle.len == 0)
	{
		return true;
	}
	for (size_t i = 0; i + needle.len <= haystack.len; ++i)
	{
		if (memcmp(haystack.p + i, needle.p, needle.len) == 0)
		{
			return true;
		}
	}
	return false;
}

static bool join_dir(rt_test_run* run, const dd_string base, const char* rel, dd_string* out)
{
	dd_arena* arena = rt_test_arena(run);
	const dd_string part = text(rel);
	if (rt_path_join(arena, base, part, out) != DD_OK)
	{
		return rt_test_expect_true(run, false, text("the path joins"));
	}
	dd_error error;
	memset(&error, 0, sizeof error);
	return rt_test_expect_true(run, sys_dir_create_chain(*out, &error) == DD_OK, text("the folder is made"));
}

static bool write_reply_file(rt_test_run* run, const dd_string dir, const char* name, const char* content)
{
	dd_string path = {0};
	if (rt_path_join(rt_test_arena(run), dir, text(name), &path) != DD_OK)
	{
		return rt_test_expect_true(run, false, text("the reply file path joins"));
	}
	return rt_test_write_file(run, path, dd_string_bytes(text(content)));
}

// The codemodel-v2 query under a build folder, <binary>/.cmake/api/v1/query/codemodel-v2, joined and not made.
static bool query_of(rt_test_run* run, const dd_string binary_dir, dd_string* query)
{
	static const char* const parts[] = {".cmake", "api", "v1", "query", "codemodel-v2"};
	dd_string path = binary_dir;
	for (size_t i = 0; i < sizeof parts / sizeof parts[0]; ++i)
	{
		if (rt_path_join(rt_test_arena(run), path, text(parts[i]), &path) != DD_OK)
		{
			return rt_test_expect_true(run, false, text("the query path joins"));
		}
	}
	*query = path;
	return true;
}

static bool write_fake_file_api_reply(rt_test_run* run, const dd_string binary_dir, const char* target_name,
                                      const char* target_type, const char* artifact_rel, const char* config_name)
{
	dd_string dir = binary_dir;
	static const char* const parts[] = {".cmake", "api", "v1", "reply"};
	for (size_t i = 0; i < sizeof parts / sizeof parts[0]; ++i)
	{
		if (!join_dir(run, dir, parts[i], &dir))
		{
			return false;
		}
	}
	if (!write_reply_file(
	        run, dir, "index-2026-12-10T00-00-00-0001.json",
	        "{\"objects\":[{\"kind\":\"codemodel\",\"version\":{\"major\":2,\"minor\":6},"
	        "\"jsonFile\":\"codemodel-v2-test.json\"}]}"))
	{
		return false;
	}
	char codemodel[512];
	(void)snprintf(
	    codemodel, sizeof codemodel,
	    "{\"configurations\":[{\"name\":\"%s\",\"targets\":[{\"name\":\"%s\",\"jsonFile\":\"target-%s.json\"}]}]}",
	    config_name, target_name, target_name);
	if (!write_reply_file(run, dir, "codemodel-v2-test.json", codemodel))
	{
		return false;
	}
	char target_file[128];
	(void)snprintf(target_file, sizeof target_file, "target-%s.json", target_name);
	char target_json[512];
	(void)snprintf(
	    target_json, sizeof target_json,
	    "{\"name\":\"%s\",\"type\":\"%s\",\"paths\":{\"source\":\".\",\"build\":\".\"},"
	    "\"artifacts\":[{\"path\":\"%s\"}]}",
	    target_name, target_type, artifact_rel);
	return write_reply_file(run, dir, target_file, target_json);
}

static const char sample_presets_json[] =
    "{\n"
    "  \"version\": 3,\n"
    "  \"configurePresets\": [\n"
    "    {\n"
    "      \"name\": \"base\",\n"
    "      \"hidden\": true,\n"
    "      \"generator\": \"Ninja\",\n"
    "      \"binaryDir\": \"${sourceDir}/build/${presetName}\"\n"
    "    },\n"
    "    {\n"
    "      \"name\": \"windows\",\n"
    "      \"hidden\": true,\n"
    "      \"inherits\": \"base\",\n"
    "      \"condition\": { \"type\": \"equals\", \"lhs\": \"${hostSystemName}\", \"rhs\": \"Windows\" },\n"
    "      \"cacheVariables\": { \"CMAKE_C_COMPILER\": \"cl\", \"CMAKE_CXX_COMPILER\": \"cl\" }\n"
    "    },\n"
    "    {\n"
    "      \"name\": \"linux\",\n"
    "      \"hidden\": true,\n"
    "      \"inherits\": \"base\",\n"
    "      \"condition\": { \"type\": \"equals\", \"lhs\": \"${hostSystemName}\", \"rhs\": \"Linux\" },\n"
    "      \"cacheVariables\": { \"CMAKE_C_COMPILER\": \"gcc\", \"CMAKE_CXX_COMPILER\": \"g++\" }\n"
    "    },\n"
    "    {\n"
    "      \"name\": \"debug\",\n"
    "      \"displayName\": \"Debug (x64 Windows)\",\n"
    "      \"inherits\": \"windows\",\n"
    "      \"cacheVariables\": { \"CMAKE_BUILD_TYPE\": \"Debug\" }\n"
    "    },\n"
    "    {\n"
    "      \"name\": \"release\",\n"
    "      \"displayName\": \"Release (x64 Windows)\",\n"
    "      \"inherits\": \"windows\",\n"
    "      \"cacheVariables\": { \"CMAKE_BUILD_TYPE\": \"Release\" }\n"
    "    },\n"
    "    {\n"
    "      \"name\": \"linux-debug\",\n"
    "      \"displayName\": \"Debug (x64 Linux)\",\n"
    "      \"inherits\": \"linux\",\n"
    "      \"cacheVariables\": { \"CMAKE_BUILD_TYPE\": \"Debug\" }\n"
    "    },\n"
    "    {\n"
    "      \"name\": \"linux-release\",\n"
    "      \"displayName\": \"Release (x64 Linux)\",\n"
    "      \"inherits\": \"linux\",\n"
    "      \"cacheVariables\": { \"CMAKE_BUILD_TYPE\": \"Release\" }\n"
    "    }\n"
    "  ],\n"
    "  \"buildPresets\": [\n"
    "    { \"name\": \"debug\", \"configurePreset\": \"debug\" },\n"
    "    { \"name\": \"release\", \"configurePreset\": \"release\" },\n"
    "    { \"name\": \"linux-debug\", \"configurePreset\": \"linux-debug\" },\n"
    "    { \"name\": \"linux-release\", \"configurePreset\": \"linux-release\" }\n"
    "  ],\n"
    "  \"testPresets\": [\n"
    "    { \"name\": \"debug\", \"configurePreset\": \"debug\" },\n"
    "    { \"name\": \"debug-checks\", \"displayName\": \"Debug Checks\", \"configurePreset\": \"debug\" },\n"
    "    { \"name\": \"release\", \"configurePreset\": \"release\" },\n"
    "    { \"name\": \"linux-debug\", \"configurePreset\": \"linux-debug\" }\n"
    "  ]\n"
    "}\n";

static void should_parse_cmake_presets_and_conditions(rt_test_run* run)
{
	dd_arena* arena = rt_test_arena(run);
	const dd_string root = text("C:\\work\\sample");

	rt_cmake_project win;
	if (!rt_test_expect_true(
	        run,
	        rt_cmake_parse_presets(root, text(sample_presets_json), (dd_string){0}, text("Windows"), arena, &win) ==
	            DD_OK,
	        text("Windows presets parse")))
	{
		return;
	}
	rt_test_expect_true(run, win.valid && win.has_presets, text("valid CMakePresets project"));
	if (!rt_test_expect_equal_size(run, 2, win.configure_count, text("only Windows visible presets")))
	{
		return;
	}
	rt_test_expect_equal_string(run, text("debug"), win.configure[0].name, text("debug preset kept"));
	rt_test_expect_equal_string(run, text("release"), win.configure[1].name, text("release preset kept"));
	rt_test_expect_equal_string(run, text("Ninja"), win.configure[0].generator,
	                            text("generator inherited from hidden base"));
	// needs_msvc_env has no public C function; check the fields that drive it on Windows.
	rt_test_expect_true(run, !win.configure[0].multi_config && dd_string_eq(win.configure[0].cxx_compiler, text("cl")),
	                    text("Ninja + cl needs MSVC env on Windows"));
	rt_test_expect_true(run, rt_cmake_test_for(&win, text("debug")) != NULL, text("debug has a test preset"));
	size_t debug_tests = 0;
	for (size_t i = 0; i < win.test_count; ++i)
	{
		if (dd_string_eq(win.test[i].configure_preset, text("debug")))
		{
			++debug_tests;
		}
	}
	rt_test_expect_equal_size(run, 2, debug_tests, text("debug has both debug and debug-checks test presets"));

	rt_cmake_project lin;
	const dd_status lin_st =
	    rt_cmake_parse_presets(root, text(sample_presets_json), (dd_string){0}, text("Linux"), arena, &lin);
	if (!rt_test_expect_true(run, lin_st == DD_OK, text("Linux presets parse")))
	{
		return;
	}
	if (!rt_test_expect_equal_size(run, 2, lin.configure_count, text("only Linux visible presets")))
	{
		return;
	}
	rt_test_expect_equal_string(run, text("linux-debug"), lin.configure[0].name, text("linux-debug preset kept"));
	rt_test_expect_equal_string(run, text("g++"), lin.configure[0].cxx_compiler,
	                            text("Linux preset uses g++, never cl"));

	const dd_string vendor_only = text(
	    "{\n"
	    "\t\"version\": 3,\n"
	    "\t\"configurePresets\": [\n"
	    "\t\t{\"name\":\"win-only\",\"generator\":\"Ninja\","
	    "\"vendor\":{\"microsoft.com/VisualStudioSettings/CMake/1.0\":{\"hostOS\":[\"Windows\"]}}}\n"
	    "\t]\n"
	    "}\n");
	rt_cmake_project vendor_win;
	rt_cmake_project vendor_lin;
	(void)rt_cmake_parse_presets(root, vendor_only, (dd_string){0}, text("Windows"), arena, &vendor_win);
	(void)rt_cmake_parse_presets(root, vendor_only, (dd_string){0}, text("Linux"), arena, &vendor_lin);
	rt_test_expect_equal_size(run, 1, vendor_win.configure_count, text("vendor hostOS matches Windows"));
	rt_test_expect_equal_size(run, 0, vendor_lin.configure_count, text("vendor hostOS excludes Linux"));

	const dd_string user_json = text(
	    "{\n"
	    "\t\"version\": 3,\n"
	    "\t\"configurePresets\": [\n"
	    "\t\t{\"name\":\"local-asan\",\"inherits\":\"debug\",\"displayName\":\"Local ASan\"}\n"
	    "\t]\n"
	    "}\n");
	rt_cmake_project merged;
	(void)rt_cmake_parse_presets(root, text(sample_presets_json), user_json, text("Windows"), arena, &merged);
	rt_test_expect_equal_size(run, 3, merged.configure_count, text("CMakeUserPresets merges with CMakePresets"));
	const rt_cmake_configure* local_asan = NULL;
	for (size_t i = 0; i < merged.configure_count; ++i)
	{
		if (dd_string_eq(merged.configure[i].name, text("local-asan")))
		{
			local_asan = &merged.configure[i];
			break;
		}
	}
	if (rt_test_expect_true(run, local_asan != NULL, text("user preset present")))
	{
		rt_test_expect_equal_string(run, text("Ninja"), local_asan->generator,
		                            text("user preset inherits from repo preset"));
	}

	dd_string cmakelists_path = {0};
	if (!rt_test_file(run, text("CMakeLists.txt"), &cmakelists_path))
	{
		return;
	}
	if (!rt_test_write_file(run, cmakelists_path,
	                        dd_string_bytes(text("cmake_minimum_required(VERSION 3.21)\nproject(plain)\n"))))
	{
		return;
	}
	rt_cmake_project plain;
	if (!rt_test_expect_true(run, rt_cmake_read(rt_path_parent(cmakelists_path), arena, &plain) == DD_OK,
	                         text("fallback CMakeLists.txt reads")))
	{
		return;
	}
	rt_test_expect_true(run, plain.valid && !plain.has_presets && plain.has_cmakelists,
	                    text("fallback CMakeLists.txt"));
	if (rt_test_expect_equal_size(run, 2, plain.configure_count, text("synthesized Debug and Release")))
	{
		rt_test_expect_true(run, plain.configure[0].synthetic, text("marked synthetic"));
	}
}

static void should_read_cmake_file_api_targets_and_includes(rt_test_run* run)
{
	dd_arena* arena = rt_test_arena(run);
	dd_string marker = {0};
	if (!rt_test_file(run, text("marker.txt"), &marker))
	{
		return;
	}
	const dd_string root = rt_path_parent(marker);
	dd_string build = {0};
	dd_string bin = {0};
	if (!join_dir(run, root, "build", &build) || !join_dir(run, build, "debug", &bin))
	{
		return;
	}

	rt_test_expect_true(run, rt_cmake_ensure_file_api_query(bin), text("File API query written"));
	dd_string query = {0};
	if (!query_of(run, bin, &query))
	{
		return;
	}
	rt_test_expect_true(run, rt_cmake_path_exists(query), text("codemodel-v2 query exists"));

	if (!write_fake_file_api_reply(run, bin, "demo", "EXECUTABLE", "../../exe/demo.exe", "Debug"))
	{
		return;
	}
	const rt_cmake_target* targets = NULL;
	size_t target_count = 0;
	if (!rt_test_expect_true(run, rt_cmake_read_targets(bin, text("Debug"), arena, &targets, &target_count) == DD_OK,
	                         text("File API targets read")))
	{
		return;
	}
	if (!rt_test_expect_equal_size(run, 1, target_count, text("one target read from codemodel-v2")))
	{
		return;
	}
	rt_test_expect_equal_string(run, text("demo"), targets[0].name, text("target name"));
	rt_test_expect_true(
	    run,
	    dd_string_eq(targets[0].type, text("EXECUTABLE")) && targets[0].artifact_path.len != 0 &&
	        rt_cmake_default_run_target(targets, target_count, text("demo")) == &targets[0],
	    text("EXECUTABLE with artifact is runnable"));
	rt_test_expect_true(run, contains_text(targets[0].artifact_path, text("demo.exe")), text("artifact path resolved"));

	const dd_string* incs = NULL;
	size_t inc_count = 0;
	const dd_string cc_json = text(
	    "[\n"
	    "\t{\"directory\": \"C:/work/build/debug\", \"command\": "
	    "\"cl.exe /IC:/work/include -I../libdesktop/include -isystem C:/ext/inc main.cpp\"}\n"
	    "]\n");
	if (rt_test_expect_true(run, rt_cmake_parse_includes(cc_json, arena, &incs, &inc_count) == DD_OK,
	                         text("compile_commands includes parse")))
	{
		rt_test_expect_equal_size(run, 3, inc_count, text("extracted /I, -I and -isystem include dirs"));
	}

	dd_string inc_name = {0};
	bool angled = true;
	rt_test_expect_true(
	    run,
	    rt_cmake_include_directive(text("  #include \"foo/bar.h\" // comment"), &inc_name, &angled) &&
	        dd_string_eq(inc_name, text("foo/bar.h")) && !angled,
	    text("quoted include parsed"));
	rt_test_expect_true(
	    run,
	    rt_cmake_include_directive(text("#include <libdesktop/core.h>"), &inc_name, &angled) &&
	        dd_string_eq(inc_name, text("libdesktop/core.h")) && angled,
	    text("angled include parsed"));
}

static void should_parse_cmake_presets_and_conditions_case(dd_test* t)
{
	rt_test_case(t, should_parse_cmake_presets_and_conditions);
}

static void should_read_cmake_file_api_targets_and_includes_case(dd_test* t)
{
	rt_test_case(t, should_read_cmake_file_api_targets_and_includes);
}

// A build folder not made yet gets the query and its folders in one call, and a second call finds the query written.
static void should_write_the_file_api_query_into_a_build_folder_not_made_yet(rt_test_run* run)
{
	dd_string marker = {0};
	if (!rt_test_file(run, text("marker.txt"), &marker))
	{
		return;
	}
	dd_string build = {0};
	dd_string bin = {0};
	if (rt_path_join(rt_test_arena(run), rt_path_parent(marker), text("build"), &build) != DD_OK ||
	    rt_path_join(rt_test_arena(run), build, text("fresh"), &bin) != DD_OK)
	{
		(void)rt_test_expect_true(run, false, text("the build folder path joins"));
		return;
	}
	rt_test_expect_true(run, !rt_cmake_path_exists(bin), text("the build folder is not made yet"));
	rt_test_expect_true(run, rt_cmake_ensure_file_api_query(bin), text("the query is written with its folders made"));
	dd_string query = {0};
	if (!query_of(run, bin, &query))
	{
		return;
	}
	rt_test_expect_true(run, rt_cmake_path_exists(query), text("the codemodel-v2 query exists"));
	rt_test_expect_true(run, rt_cmake_ensure_file_api_query(bin) && rt_cmake_path_exists(query),
	                    text("a second call finds the query written"));
}

static void should_write_the_file_api_query_into_a_build_folder_not_made_yet_case(dd_test* t)
{
	rt_test_case(t, should_write_the_file_api_query_into_a_build_folder_not_made_yet);
}

static const dd_test_case cases[] = {
	{"should_parse_cmake_presets_and_conditions", should_parse_cmake_presets_and_conditions_case},
	{"should_read_cmake_file_api_targets_and_includes", should_read_cmake_file_api_targets_and_includes_case},
	{"should_write_the_file_api_query_into_a_build_folder_not_made_yet",
     should_write_the_file_api_query_into_a_build_folder_not_made_yet_case},
};

const dd_test_suite rt_cmake_suite = {"cmake", cases, sizeof cases / sizeof cases[0]};
