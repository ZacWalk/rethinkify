// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Owner: WP6. The tests of rt_projects.c: the first twelve project cases of tests_projects.cpp, under its "// Projects". Each case
// writes its files into a folder of the run's own and detects through rt_projects_detect_block, which starts no process: a Visual
// Studio need is given vs_searched, so vswhere is never run. The last case runs a detection as the app does, on an
// empty folder.

#include "rt_projects.h"

#include "rt_test_support.h"

#include "rt_app.h"
#include "rt_main.h"
#include "rt_path.h"
#include "rt_seams.h"
#include "rt_ui.h"
#include "rt_util.h"

#include "libdesktop/sys/thread.h"
#include "libdesktop/sys/transfer.h"

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define PROJECTS_FILES_MAX 64
#define PROJECTS_ROOTS_MAX 4
#define PROJECTS_BLOCKS_MAX 8
#define PROJECTS_TEXT_MAX 1024

// A case's folder: one folder of the run's own, holding the files the case writes. Every file is given to the detection as a
// manifest, and the detection reads only the manifest names among them.
typedef struct fixture
{
	rt_test_run* run;
	dd_arena* arena;
	dd_string base;
	dd_string manifests[PROJECTS_FILES_MAX];
	size_t manifest_count;
	rt_projects_root repos[PROJECTS_ROOTS_MAX];
	size_t repo_count;
	const dd_block* blocks[PROJECTS_BLOCKS_MAX];
	size_t block_count;
} fixture;

static uint32_t fixtures_begun;

static dd_string lit(const char* text)
{
	return dd_string_cstr(text);
}

// The parts laid end to end, in arena; empty when the arena is full.
static dd_string text_of(dd_arena* arena, const size_t count, ...)
{
	size_t total = 0;
	va_list args;
	va_start(args, count);
	for (size_t i = 0; i < count; ++i) total += va_arg(args, dd_string).len;
	va_end(args);
	uint8_t* p = dd_arena_alloc_uninit(arena, total == 0 ? 1 : total, 1);
	if (p == NULL) return ld_string_make(NULL, 0);
	size_t at = 0;
	va_start(args, count);
	for (size_t i = 0; i < count; ++i)
	{
		const dd_string part = va_arg(args, dd_string);
		if (part.len != 0) memcpy(p + at, part.p, part.len);
		at += part.len;
	}
	va_end(args);
	return ld_string_make(p, total);
}

// The text with each / made the host's separator, in arena.
static dd_string native_path(dd_arena* arena, const dd_string text)
{
	uint8_t* p = dd_arena_alloc_uninit(arena, text.len == 0 ? 1 : text.len, 1);
	if (p == NULL) return ld_string_make(NULL, 0);
	for (size_t i = 0; i < text.len; ++i) p[i] = (uint8_t)(text.p[i] == '/' ? rt_path_separator() : text.p[i]);
	return ld_string_make(p, text.len);
}

// The text in single quotes as a shell reads them, in arena: PowerShell doubles each ', sh writes each as '\''.
static dd_string quoted(dd_arena* arena, const dd_string text, const bool powershell)
{
	uint8_t* p = dd_arena_alloc_uninit(arena, text.len * 4 + 2, 1);
	if (p == NULL) return ld_string_make(NULL, 0);
	size_t n = 0;
	p[n++] = '\'';
	for (size_t i = 0; i < text.len; ++i)
	{
		if (text.p[i] == '\'' && !powershell)
		{
			memcpy(p + n, "'\\''", 4);
			n += 4;
			continue;
		}
		p[n++] = text.p[i];
		if (text.p[i] == '\'') p[n++] = '\'';
	}
	p[n++] = '\'';
	return ld_string_make(p, n);
}

// Makes the case's folder in the run's folder, under a number no other case of the run has. False, with the failure recorded,
// when it cannot be made.
static bool fixture_begin(fixture* fx, rt_test_run* run)
{
	memset(fx, 0, sizeof *fx);
	fx->run = run;
	fx->arena = rt_test_arena(run);
	dd_string probe = ld_string_make(NULL, 0);
	if (!rt_test_file(run, lit("projects.txt"), &probe)) return false;
	char name[32];
	(void)snprintf(name, sizeof name, "projects-%" PRIu32, (uint32_t)++fixtures_begun);
	const bool joined = rt_path_join(fx->arena, rt_path_parent(probe), lit(name), &fx->base) == DD_OK;
	dd_error error;
	memset(&error, 0, sizeof error);
	const bool made = joined && sys_dir_create_chain(fx->base, &error) == DD_OK;
	(void)rt_test_expect_true(run, made, lit("the case's folder is made"));
	return made;
}

static void fixture_end(fixture* fx)
{
	for (size_t i = 0; i < fx->block_count; ++i) rt_block_free(fx->blocks[i]);
}

// The path of rel, with / between its folders, beneath the case's folder, in arena.
static dd_string fixture_path(fixture* fx, const dd_string rel)
{
	const dd_string native = native_path(fx->arena, rel);
	dd_string path = ld_string_make(NULL, 0);
	if (native.p == NULL || rt_path_join(fx->arena, fx->base, native, &path) != DD_OK) return ld_string_make(NULL, 0);
	return path;
}

// Writes text to rel beneath the case's folder, making its folders, and adds the file to the manifests the detection is given.
static void fixture_put(fixture* fx, const dd_string rel, const dd_string text)
{
	const dd_string path = fixture_path(fx, rel);
	dd_error error;
	memset(&error, 0, sizeof error);
	if (path.p == NULL || sys_dir_create_chain(rt_path_parent(path), &error) != DD_OK)
	{
		(void)rt_test_expect_true(fx->run, false, lit("the test's folder is made"));
		return;
	}
	if (!rt_test_write_file(fx->run, path, dd_string_bytes(text))) return;
	if (fx->manifest_count == PROJECTS_FILES_MAX)
	{
		(void)rt_test_expect_true(fx->run, false, lit("the case writes fewer files"));
		return;
	}
	fx->manifests[fx->manifest_count++] = path;
}

static void fixture_write(fixture* fx, const char* rel, const char* text)
{
	fixture_put(fx, lit(rel), lit(text));
}

static void fixture_touch(fixture* fx, const char* rel)
{
	fixture_put(fx, lit(rel), lit("\n"));
}

static void fixture_make_folder(fixture* fx, const char* rel)
{
	dd_error error;
	memset(&error, 0, sizeof error);
	const dd_string path = fixture_path(fx, lit(rel));
	(void)rt_test_expect_true(fx->run, path.p != NULL && sys_dir_create_chain(path, &error) == DD_OK,
	                          lit("the test's folder is made"));
}

// A repository of the case: the folder at rel, named name.
static void fixture_repository(fixture* fx, const char* rel, const char* name)
{
	if (fx->repo_count == PROJECTS_ROOTS_MAX)
	{
		(void)rt_test_expect_true(fx->run, false, lit("the case has fewer repositories"));
		return;
	}
	rt_projects_root* root = &fx->repos[fx->repo_count++];
	root->path = fixture_path(fx, lit(rel));
	root->name = lit(name);
	root->is_repo = true;
}

// The detection of the case's manifests over its repositories, or else over its folder, which is the repository "repo". Visual
// Studio is marked searched, so a Windows project that needs it starts no vswhere.
static const dd_block* fixture_detect(fixture* fx, const bool powershell, const char* host)
{
	const rt_projects_root folder = {fx->base, lit("repo"), true};
	const rt_projects_root* roots = &folder;
	size_t count = 1;
	if (fx->repo_count != 0)
	{
		roots = fx->repos;
		count = fx->repo_count;
	}
	const dd_block* block = rt_projects_detect_block(roots, count, fx->manifests, fx->manifest_count, powershell,
	                                                 lit(host), ld_string_make(NULL, 0), true);
	if (block == NULL) return NULL;
	if (fx->block_count == PROJECTS_BLOCKS_MAX)
	{
		rt_block_free(block);
		(void)rt_test_expect_true(fx->run, false, lit("the case detects fewer times"));
		return NULL;
	}
	fx->blocks[fx->block_count++] = block;
	return block;
}

// The number of projects a detection's block holds.
static size_t project_count(const dd_block* block)
{
	rt_project p;
	size_t count = 0;
	while (rt_projects_block_at(block, count, &p)) ++count;
	return count;
}

// The first count projects of block, each read into out; an index the block lacks reads as an empty project.
static void read_projects(const dd_block* block, rt_project* out, const size_t count)
{
	for (size_t i = 0; i < count; ++i) (void)rt_projects_block_at(block, i, &out[i]);
}

static void expect_bool(rt_test_run* run, const bool expected, const bool actual, const dd_string message)
{
	(void)rt_test_expect_equal_string(run, lit(expected ? "true" : "false"), lit(actual ? "true" : "false"), message);
}

// The kind, name, detail and command lines of a project, each checked under the name the C++ case gives it.
static void expect_project(rt_test_run* run, const rt_project* p, const dd_string kind, const dd_string name,
                           const dd_string detail, const dd_string run_command, const dd_string build,
                           const dd_string test)
{
	dd_arena* arena = rt_test_arena(run);
	(void)rt_test_expect_equal_string(run, kind, rt_projects_kind_name(p->kind), text_of(arena, 2, name, lit(" kind")));
	(void)rt_test_expect_equal_string(run, name, p->name, lit("name"));
	(void)rt_test_expect_equal_string(run, detail, p->detail, text_of(arena, 2, name, lit(" detail")));
	(void)rt_test_expect_equal_string(run, run_command, p->commands[RT_PROJECT_RUN],
	                                  text_of(arena, 2, name, lit(" run")));
	(void)rt_test_expect_equal_string(run, build, p->commands[RT_PROJECT_BUILD],
	                                  text_of(arena, 2, name, lit(" build")));
	(void)rt_test_expect_equal_string(run, test, p->commands[RT_PROJECT_TEST], text_of(arena, 2, name, lit(" test")));
}

// A CMake File API reply under binary_dir that names these executables, as CMake writes one when it configures.
static void fixture_file_api_reply(fixture* fx, const char* binary_dir, const char* const* names, const size_t count)
{
	dd_arena* arena = fx->arena;
	const dd_string reply = text_of(arena, 2, lit(binary_dir), lit("/.cmake/api/v1/reply/"));
	ld_string_buf targets = ld_string_buf_make(dd_arena_bytes(arena, PROJECTS_TEXT_MAX));
	for (size_t i = 0; i < count; ++i)
	{
		const dd_string name = lit(names[i]);
		const dd_string file = text_of(arena, 3, lit("target-"), name, lit(".json"));
		if (i != 0) ld_string_buf_add(&targets, lit(","));
		ld_string_buf_add(&targets,
		                  text_of(arena, 5, lit("{\"name\":\""), name, lit("\",\"jsonFile\":\""), file, lit("\"}")));
		fixture_put(
			fx, text_of(arena, 2, reply, file),
			text_of(
				arena, 5, lit("{\"name\":\""), name,
				lit("\",\"type\":\"EXECUTABLE\",\"paths\":{\"source\":\".\",\"build\":\".\"},\"artifacts\":[{\"path\":\""),
				name, lit(".exe\"}]}")));
	}
	fixture_put(fx, text_of(arena, 2, reply, lit("index-2026-12-11T00-00-00-0001.json")),
	            lit("{\"objects\":[{\"kind\":\"codemodel\",\"jsonFile\":\"codemodel-v2-test.json\"}]}"));
	fixture_put(fx, text_of(arena, 2, reply, lit("codemodel-v2-test.json")),
	            text_of(arena, 3, lit("{\"configurations\":[{\"name\":\"Debug\",\"targets\":["),
	                    ld_string_buf_text(&targets), lit("]}]}")));
}

static const char demo_presets[] =
	"{\n"
	"\t\"version\": 3,\n"
	"\t\"configurePresets\": [\n"
	"\t\t{\n"
	"\t\t\t\"name\": \"debug\",\n"
	"\t\t\t\"displayName\": \"Debug\",\n"
	"\t\t\t\"generator\": \"Ninja\",\n"
	"\t\t\t\"binaryDir\": \"${sourceDir}/build/${presetName}\",\n"
	"\t\t\t\"architecture\": { \"value\": \"x64\", \"strategy\": \"external\" },\n"
	"\t\t\t\"cacheVariables\": { \"CMAKE_BUILD_TYPE\": \"Debug\", \"CMAKE_CXX_COMPILER\": \"cl\" }\n"
	"\t\t}\n"
	"\t],\n"
	"\t\"buildPresets\": [ { \"name\": \"debug\", \"configurePreset\": \"debug\" } ],\n"
	"\t\"testPresets\": [ { \"name\": \"debug\", \"configurePreset\": \"debug\" } ]\n"
	"}\n";

static const char spaced_presets[] = "{\n"
									 "\t\"version\": 3,\n"
									 "\t\"configurePresets\": [\n"
									 "\t\t{\n"
									 "\t\t\t\"name\": \"dev\",\n"
									 "\t\t\t\"generator\": \"Ninja\",\n"
									 "\t\t\t\"binaryDir\": \"${sourceDir}/out dir\",\n"
									 "\t\t\t\"cacheVariables\": { \"CMAKE_BUILD_TYPE\": \"Debug\" }\n"
									 "\t\t}\n"
									 "\t]\n"
									 "}\n";

static const char arm64_presets[] =
	"{\n"
	"\t\"version\": 3,\n"
	"\t\"configurePresets\": [\n"
	"\t\t{\n"
	"\t\t\t\"name\": \"debug\",\n"
	"\t\t\t\"generator\": \"Ninja\",\n"
	"\t\t\t\"binaryDir\": \"${sourceDir}/build/${presetName}\",\n"
	"\t\t\t\"architecture\": { \"value\": \"arm64\", \"strategy\": \"external\" },\n"
	"\t\t\t\"cacheVariables\": { \"CMAKE_BUILD_TYPE\": \"Debug\", \"CMAKE_CXX_COMPILER\": \"cl\" }\n"
	"\t\t}\n"
	"\t],\n"
	"\t\"buildPresets\": [ { \"name\": \"debug\", \"configurePreset\": \"debug\" } ]\n"
	"}\n";

static const char* const demo_names[] = {"demo", "demo_tests"};

static void should_run_a_repository_through_its_dd_script(rt_test_run* run)
{
	fixture fx;
	if (!fixture_begin(&fx, run)) return;
	fixture_touch(&fx, "dd.ps1");
	fixture_touch(&fx, "dd");
	fixture_write(&fx, "CMakeLists.txt", "cmake_minimum_required(VERSION 3.21)\nproject(app)\n");
	fixture_write(&fx, "CMakePresets.json", demo_presets);
	const dd_string folder_name = rt_path_leaf(fx.base);

	const dd_block* ps = fixture_detect(&fx, true, "Windows");
	rt_test_expect_equal_size(run, 1, project_count(ps), lit("dd and CMake in one folder are one project"));
	rt_project p;
	(void)rt_projects_block_at(ps, 0, &p);
	expect_project(run, &p, lit("dd"), folder_name, lit("dd"), lit("& .\\dd.ps1 run"), lit("& .\\dd.ps1 build"),
	               lit("& .\\dd.ps1 test"));
	rt_test_expect_equal_string(run, lit("repo"), p.repository, lit("repository"));
	rt_test_expect_equal_i64(run, 0, p.depth, lit("depth"));
	expect_bool(run, false, p.needs_msvc, lit("dd enters Visual Studio's environment itself"));

	const dd_block* sh = fixture_detect(&fx, false, "Linux");
	rt_test_expect_equal_size(run, 1, project_count(sh), lit("one project in sh"));
	(void)rt_projects_block_at(sh, 0, &p);
	expect_project(run, &p, lit("dd"), folder_name, lit("dd"), lit("./dd run"), lit("./dd build"), lit("./dd test"));
	fixture_end(&fx);
}

static void should_not_list_a_cmake_subdirectory_as_a_project(rt_test_run* run)
{
	fixture fx;
	if (!fixture_begin(&fx, run)) return;
	dd_arena* arena = fx.arena;
	fixture_write(&fx, "CMakeLists.txt",
	              "cmake_minimum_required(VERSION 3.21)\nproject(Outer LANGUAGES CXX)\nadd_subdirectory(lib)\n");
	fixture_write(&fx, "lib/CMakeLists.txt", "project (inner)\nadd_library(inner inner.cpp)\n");
	fixture_write(&fx, "lib/detail/CMakeLists.txt", "add_library(detail detail.cpp)\n");
	fixture_write(&fx, "rust/Cargo.toml", "[package]\nname = \"helper\"\n");
	fixture_write(&fx, "rust/src/main.rs", "fn main() {}\n");

	const dd_block* found = fixture_detect(&fx, true, "Windows");
	rt_test_expect_equal_size(run, 2, project_count(found), lit("the CMake root and the crate beside it"));
	const dd_string bin = native_path(arena, lit("build/debug"));
	const dd_string configure = text_of(arena, 3, lit("cmake -S . -B "), bin, lit(" -DCMAKE_BUILD_TYPE=Debug"));
	const dd_string build = text_of(arena, 3, lit("cmake --build "), bin, lit(" --config Debug"));
	rt_project p[2];
	read_projects(found, p, 2);
	expect_project(run, &p[0], lit("CMake"), lit("Outer"), lit("CMake \xC2\xB7 Debug"), p[0].commands[RT_PROJECT_RUN],
	               text_of(arena, 4, configure, lit("; if ($LASTEXITCODE -eq 0) { "), build, lit(" }")),
	               text_of(arena, 6, configure, lit("; if ($LASTEXITCODE -eq 0) { "), build,
	                       lit("; if ($LASTEXITCODE -eq 0) { ctest --test-dir "), bin, lit(" -C Debug } }")));
	expect_project(run, &p[1], lit("Cargo"), lit("helper"), lit("Cargo \xC2\xB7 binary"), lit("cargo run"),
	               lit("cargo build"), lit("cargo test"));
	rt_test_expect_equal_i64(run, 1, p[1].depth, lit("the crate is a folder below the root"));
	fixture_end(&fx);
}

static void should_build_test_and_run_a_cmake_preset(rt_test_run* run)
{
	fixture fx;
	if (!fixture_begin(&fx, run)) return;
	dd_arena* arena = fx.arena;
	fixture_write(&fx, "CMakeLists.txt", "# project(commented)\nproject(demo VERSION 1.0)\n");
	fixture_write(&fx, "CMakePresets.json", demo_presets);

	const dd_block* before = fixture_detect(&fx, true, "Windows");
	rt_test_expect_equal_size(run, 1, project_count(before), lit("one CMake project"));
	const dd_string configure = lit("cmake --preset debug; if ($LASTEXITCODE -eq 0) { ");
	rt_project p;
	(void)rt_projects_block_at(before, 0, &p);
	expect_project(
		run, &p, lit("CMake"), lit("demo"), lit("CMake \xC2\xB7 Debug"),
		text_of(
			arena, 2, configure,
			lit("cmake --build --preset debug; if ($LASTEXITCODE -eq 0) { Write-Host 'Built. The executable is not known "
	            "until CMake has configured the project: Run again to launch it.' } }")),
		text_of(arena, 2, configure, lit("cmake --build --preset debug }")),
		text_of(arena, 2, configure,
	            lit("cmake --build --preset debug; if ($LASTEXITCODE -eq 0) { ctest --preset debug } }")));
	expect_bool(run, true, p.needs_msvc, lit("Ninja with cl needs Visual Studio's environment"));
	rt_test_expect_equal_string(run, lit("x64"), p.msvc_arch, lit("the preset's architecture"));
	expect_bool(run, false, rt_cmake_path_exists(fixture_path(&fx, lit("build"))),
	            lit("detection makes no build folder"));

	fixture_touch(&fx, "build/debug/CMakeCache.txt");
	fixture_file_api_reply(&fx, "build/debug", demo_names, 2);
	const dd_string artifact = fixture_path(&fx, lit("build/debug/demo.exe"));

	const dd_block* after = fixture_detect(&fx, true, "Windows");
	rt_test_expect_true(run,
	                    rt_cmake_path_exists(fixture_path(&fx, lit("build/debug/.cmake/api/v1/query/codemodel-v2"))),
	                    lit("an existing build folder is given the File API query its next configure answers"));
	(void)rt_projects_block_at(after, 0, &p);
	expect_project(run, &p, lit("CMake"), lit("demo"), lit("CMake \xC2\xB7 Debug"),
	               text_of(arena, 3, lit("cmake --build --preset debug; if ($LASTEXITCODE -eq 0) { & "),
	                       quoted(arena, artifact, true), lit(" }")),
	               lit("cmake --build --preset debug"),
	               lit("cmake --build --preset debug; if ($LASTEXITCODE -eq 0) { ctest --preset debug }"));

	const dd_block* posix = fixture_detect(&fx, false, "Linux");
	(void)rt_projects_block_at(posix, 0, &p);
	rt_test_expect_equal_string(run,
	                            text_of(arena, 2, lit("cmake --build --preset debug && "),
	                                    quoted(arena, artifact, false)),
	                            p.commands[RT_PROJECT_RUN], lit("sh chains with &&"));
	expect_bool(run, false, p.needs_msvc, lit("Linux has no Visual Studio environment"));
	rt_test_expect_equal_string(run, lit(""), p.msvc_arch, lit("no architecture without the environment"));
	fixture_end(&fx);
}

static void should_quote_what_holds_a_space(rt_test_run* run)
{
	fixture fx;
	fixture quoting;
	if (!fixture_begin(&fx, run) || !fixture_begin(&quoting, run)) return;
	fixture_write(&fx, "my app/CMakeLists.txt", "project(spaced)\n");
	fixture_write(&fx, "my app/CMakePresets.json", spaced_presets);
	fixture_write(&fx, "dotnet/My App.csproj",
	              "<Project Sdk=\"Microsoft.NET.Sdk\">\n<PropertyGroup><OutputType>Exe</OutputType></PropertyGroup>\n"
	              "</Project>\n");

	const dd_block* found = fixture_detect(&fx, true, "Windows");
	rt_test_expect_equal_size(run, 2, project_count(found), lit("a root with no manifest is not listed"));
	rt_project dotnet;
	rt_project cmake;
	(void)rt_projects_block_at(found, 0, &dotnet);
	(void)rt_projects_block_at(found, 1, &cmake);
	expect_project(run, &dotnet, lit(".NET"), lit("My App"), lit(".NET \xC2\xB7 Exe"),
	               lit("dotnet run --project 'My App.csproj'"), lit("dotnet build 'My App.csproj'"), lit(""));
	rt_test_expect_equal_string(
		run, lit("cmake --preset dev; if ($LASTEXITCODE -eq 0) { cmake --build 'out dir' --config Debug }"),
		cmake.commands[RT_PROJECT_BUILD], lit("PowerShell build folder"));

	const dd_block* posix = fixture_detect(&fx, false, "Linux");
	rt_project posix_cmake;
	(void)rt_projects_block_at(posix, 1, &posix_cmake);
	rt_test_expect_equal_string(
		run,
		lit("cmake --preset dev && cmake --build 'out dir' --config Debug && ctest --test-dir 'out dir' "
	        "-C Debug"),
		posix_cmake.commands[RT_PROJECT_TEST], lit("sh build folder"));

	fixture_write(&quoting, "it/Cargo.toml",
	              "[package]\nname = \"it\"\n\n[[bin]]\nname = \"it's\"\n\n[[bin]]\nname = \"other\"\n");
	fixture_write(&quoting, "typo/Cargo.toml",
	              "[package]\nname = \"typo\"\n\n[[bin]]\nname = \"a\xE2\x80\x99s\"\n\n[[bin]]\nname = \"other\"\n");
	const dd_block* quote_ps = fixture_detect(&quoting, true, "Windows");
	const dd_block* quote_sh = fixture_detect(&quoting, false, "Linux");
	rt_project it;
	rt_project typo;
	(void)rt_projects_block_at(quote_ps, 0, &it);
	(void)rt_projects_block_at(quote_ps, 1, &typo);
	rt_test_expect_equal_string(run, lit("cargo run --bin 'it''s'"), it.commands[RT_PROJECT_RUN],
	                            lit("PowerShell doubles a quote"));
	rt_test_expect_equal_string(run, lit("cargo run --bin 'a\xE2\x80\x99\xE2\x80\x99s'"), typo.commands[RT_PROJECT_RUN],
	                            lit("PowerShell doubles a typographic quote"));
	(void)rt_projects_block_at(quote_sh, 0, &it);
	rt_test_expect_equal_string(run, lit("cargo run --bin 'it'\\''s'"), it.commands[RT_PROJECT_RUN],
	                            lit("sh closes, escapes and reopens"));
	fixture_end(&fx);
	fixture_end(&quoting);
}

static void should_read_just_recipes_and_make_targets(rt_test_run* run)
{
	fixture fx;
	if (!fixture_begin(&fx, run)) return;
	fixture_write(&fx, "j/justfile",
	              "set shell := [\"bash\", \"-c\"]\n"
	              "build_dir := \"out\"\n"
	              "alias t := test\n"
	              "\n"
	              "# Build everything\n"
	              "build target='all':\n"
	              "    make {{target}}\n"
	              "\n"
	              "@test *args: build\n"
	              "    ./run-tests {{args}}\n"
	              "\n"
	              "runner:\n"
	              "    echo not run\n");
	fixture_write(&fx, "k/Justfile", "run addr=\"localhost:8080\":\n    serve {{addr}}\n");
	fixture_write(&fx, "m/Makefile",
	              "CC := gcc\n"
	              "OUT ::= app\n"
	              ".PHONY: all run check\n"
	              "all: app\n"
	              "app: main.o\n"
	              "\t$(CC) -o app main.o\n"
	              "%.o: %.c\n"
	              "\t$(CC) -c $<\n"
	              "run: app\n"
	              "\t./app\n"
	              "check:\n"
	              "\t./tests\n");
	fixture_write(&fx, "h/GNUmakefile", "help:\n\t@echo usage\nall: app\ntest:\n\t./t\n");
	fixture_write(&fx, "h/lib/Makefile", "all:\n\tcc -c lib.c\n");
	fixture_write(&fx, "t/justfile", "fmt:\n    cargo fmt\n");
	fixture_write(&fx, "t/Cargo.toml", "[package]\nname = \"tool\"\n");
	fixture_write(&fx, "t/src/main.rs", "fn main() {}\n");

	const dd_block* found = fixture_detect(&fx, true, "Windows");
	rt_test_expect_equal_size(run, 5, project_count(found),
	                          lit("four scripts and a crate, and no recursive make's folder"));
	rt_project p[5];
	read_projects(found, p, 5);
	expect_project(run, &p[0], lit("make"), lit("h"), lit("make \xC2\xB7 build, test"), lit(""), lit("make all"),
	               lit("make test"));
	expect_project(run, &p[1], lit("just"), lit("j"), lit("just \xC2\xB7 build, test"), lit(""), lit("just build"),
	               lit("just test"));
	expect_project(run, &p[2], lit("just"), lit("k"), lit("just \xC2\xB7 run"), lit("just run"), lit(""), lit(""));
	expect_project(run, &p[3], lit("make"), lit("m"), lit("make \xC2\xB7 run, build, test"), lit("make run"),
	               lit("make"), lit("make check"));
	expect_project(run, &p[4], lit("Cargo"), lit("tool"), lit("Cargo \xC2\xB7 binary"), lit("cargo run"),
	               lit("cargo build"), lit("cargo test"));
	fixture_end(&fx);
}

static void should_run_a_cargo_binary_and_build_a_library(rt_test_run* run)
{
	fixture fx;
	if (!fixture_begin(&fx, run)) return;
	fixture_write(&fx, "app/Cargo.toml",
	              "[package]\nname = \"app\"\ndescription = \"\"\"\n[workspace]\nname = \"trap\"\n\"\"\"\n");
	fixture_write(&fx, "app/src/main.rs", "fn main() {}\n");
	fixture_write(&fx, "lib/Cargo.toml", "[package]\nname = \"lib-core\"\n\n[lib]\npath = \"src/lib.rs\"\n");
	fixture_write(
		&fx, "multi/Cargo.toml",
		"[package]\nname = \"multi\"\n\n[[bin]]\nname = \"first\"\npath = \"src/first.rs\"\n\n[[bin]]\nname = \"second\"\n");
	fixture_write(&fx, "named/Cargo.toml",
	              "[package]\nname = \"named\"\n\n[[bin]]\nname = \"named-cli\"\npath = \"src/main.rs\"\n");
	fixture_write(&fx, "named/src/main.rs", "fn main() {}\n");

	const dd_block* found = fixture_detect(&fx, true, "Windows");
	rt_test_expect_equal_size(run, 4, project_count(found), lit("four crates"));
	rt_project p[4];
	read_projects(found, p, 4);
	expect_project(run, &p[0], lit("Cargo"), lit("app"), lit("Cargo \xC2\xB7 binary"), lit("cargo run"),
	               lit("cargo build"), lit("cargo test"));
	expect_project(run, &p[1], lit("Cargo"), lit("lib-core"), lit("Cargo \xC2\xB7 library"), lit(""),
	               lit("cargo build"), lit("cargo test"));
	expect_project(run, &p[2], lit("Cargo"), lit("multi"), lit("Cargo \xC2\xB7 binary"), lit("cargo run --bin first"),
	               lit("cargo build"), lit("cargo test"));
	expect_project(run, &p[3], lit("Cargo"), lit("named"), lit("Cargo \xC2\xB7 binary"), lit("cargo run"),
	               lit("cargo build"), lit("cargo test"));
	fixture_end(&fx);
}

static void should_list_a_cargo_workspace_and_its_binaries(rt_test_run* run)
{
	fixture fx;
	if (!fixture_begin(&fx, run)) return;
	fixture_write(&fx, "Cargo.toml",
	              "[workspace]\nmembers = [\n    \"crates/*\",\n]\nexclude = [\"crates/legacy\"]\nresolver = \"2\"\n");
	fixture_write(&fx, "crates/cli/Cargo.toml", "[package]\nname = \"cli\"\n");
	fixture_write(&fx, "crates/cli/src/main.rs", "fn main() {}\n");
	fixture_write(&fx, "crates/core/Cargo.toml", "[package]\nname = \"core\"\n");
	fixture_write(&fx, "crates/legacy/Cargo.toml", "[package]\nname = \"legacy\"\n");

	const dd_block* found = fixture_detect(&fx, true, "Windows");
	rt_test_expect_equal_size(run, 3, project_count(found), lit("a member library is not listed"));
	rt_project p[3];
	read_projects(found, p, 3);
	expect_project(run, &p[0], lit("Cargo"), rt_path_leaf(fx.base), lit("Cargo workspace"), lit(""),
	               lit("cargo build --workspace"), lit("cargo test --workspace"));
	expect_project(run, &p[1], lit("Cargo"), lit("cli"), lit("Cargo \xC2\xB7 binary"), lit("cargo run"),
	               lit("cargo build"), lit("cargo test"));
	rt_test_expect_equal_i64(run, 2, p[1].depth, lit("a member's depth"));
	expect_project(run, &p[2], lit("Cargo"), lit("legacy"), lit("Cargo \xC2\xB7 library"), lit(""), lit("cargo build"),
	               lit("cargo test"));
	fixture_end(&fx);
}

static void should_list_a_dotnet_solution_its_apps_and_tests(rt_test_run* run)
{
	fixture fx;
	if (!fixture_begin(&fx, run)) return;
	fixture_repository(&fx, "dotnet", "dotnet");
	fixture_repository(&fx, "lib", "lib");
	fixture_write(&fx, "dotnet/App.sln", "Microsoft Visual Studio Solution File, Format Version 12.00\n");
	fixture_write(&fx, "dotnet/src/App/App.csproj",
	              "<Project Sdk=\"Microsoft.NET.Sdk\">\n  <PropertyGroup>\n    <OutputType>Exe</OutputType>\n"
	              "  </PropertyGroup>\n</Project>\n");
	fixture_write(&fx, "dotnet/src/Lib/Lib.csproj", "<Project Sdk=\"Microsoft.NET.Sdk\">\n</Project>\n");
	fixture_write(&fx, "dotnet/tests/Checks/Checks.csproj",
	              "<Project Sdk=\"Microsoft.NET.Sdk\">\n  <ItemGroup>\n"
	              "    <PackageReference Include=\"Microsoft.NET.Test.Sdk\" Version=\"17.10.0\" />\n"
	              "  </ItemGroup>\n</Project>\n");
	fixture_write(&fx, "dotnet/web/Web.csproj", "<Project Sdk=\"Microsoft.NET.Sdk.Web\">\n</Project>\n");
	fixture_write(&fx, "lib/Only.csproj", "<Project Sdk=\"Microsoft.NET.Sdk\">\n</Project>\n");

	const dd_block* found = fixture_detect(&fx, true, "Windows");
	rt_test_expect_equal_size(run, 5, project_count(found), lit("a library beside others is not listed"));
	rt_project p[5];
	read_projects(found, p, 5);
	expect_project(run, &p[0], lit(".NET"), lit("App"), lit(".NET \xC2\xB7 solution"), lit(""),
	               lit("dotnet build 'App.sln'"), lit("dotnet test 'App.sln'"));
	expect_project(run, &p[1], lit(".NET"), lit("App"), lit(".NET \xC2\xB7 Exe"),
	               lit("dotnet run --project 'App.csproj'"), lit("dotnet build 'App.csproj'"), lit(""));
	expect_project(run, &p[2], lit(".NET"), lit("Checks"), lit(".NET \xC2\xB7 tests"), lit(""),
	               lit("dotnet build 'Checks.csproj'"), lit("dotnet test 'Checks.csproj'"));
	expect_project(run, &p[3], lit(".NET"), lit("Web"), lit(".NET \xC2\xB7 Exe"),
	               lit("dotnet run --project 'Web.csproj'"), lit("dotnet build 'Web.csproj'"), lit(""));
	expect_project(run, &p[4], lit(".NET"), lit("Only"), lit(".NET \xC2\xB7 library"), lit(""),
	               lit("dotnet build 'Only.csproj'"), lit(""));
	rt_test_expect_equal_string(run, lit("lib"), p[4].repository, lit("the second repository's"));
	fixture_end(&fx);
}

static void should_run_node_scripts_with_the_package_manager(rt_test_run* run)
{
	fixture fx;
	if (!fixture_begin(&fx, run)) return;
	fixture_write(&fx, "web/package.json",
	              "{\n"
	              "\t\"name\": \"@acme/web\",\n"
	              "\t\"scripts\": {\n"
	              "\t\t\"dev\": \"vite\",\n"
	              "\t\t\"build\": \"vite build\",\n"
	              "\t\t\"test\": \"echo \\\"Error: no test specified\\\" && exit 1\"\n"
	              "\t}\n"
	              "}\n");
	fixture_write(&fx, "web/pnpm-lock.yaml", "lockfileVersion: '9.0'\n");
	fixture_write(&fx, "web/node_modules/dep/package.json", "{\"name\":\"dep\",\"scripts\":{\"build\":\"tsc\"}}");
	fixture_write(&fx, ".github/actions/act/package.json", "{\"name\":\"act\",\"scripts\":{\"build\":\"ncc build\"}}");
	fixture_write(&fx, "api/package.json",
	              "{\"name\":\"api\",\"scripts\":{\"start\":\"node server.js\",\"test\":\"node --test\"}}");
	fixture_write(&fx, "bunapp/package.json", "{\"scripts\":{\"dev\":\"bun --hot index.ts\",\"test\":\"bun test\"}}");
	fixture_write(&fx, "bunapp/bun.lock", "{}\n");
	fixture_write(&fx, "docs/package.json", "{\"name\":\"docs\"}");

	const dd_block* found = fixture_detect(&fx, true, "Windows");
	rt_test_expect_equal_size(run, 3, project_count(found),
	                          lit("installed and hidden packages, and one with no scripts, are not listed"));
	rt_project p[3];
	read_projects(found, p, 3);
	expect_project(run, &p[0], lit("Node"), lit("api"), lit("Node \xC2\xB7 npm"), lit("npm start"), lit(""),
	               lit("npm test"));
	expect_project(run, &p[1], lit("Node"), lit("bunapp"), lit("Node \xC2\xB7 bun"), lit("bun run dev"), lit(""),
	               lit("bun run test"));
	expect_project(run, &p[2], lit("Node"), lit("@acme/web"), lit("Node \xC2\xB7 pnpm"), lit("pnpm dev"),
	               lit("pnpm build"), lit(""));
	fixture_end(&fx);
}

static void should_run_a_python_package_as_a_module(rt_test_run* run)
{
	fixture fx;
	if (!fixture_begin(&fx, run)) return;
	fixture_write(&fx, "tool/pyproject.toml",
	              "[project]\nname = \"my-tool\"\ndependencies = [\"rich\"]\n\n[tool.pytest.ini_options]\ntestpaths = "
	              "[\"tests\"]\n");
	fixture_write(&fx, "tool/src/my_tool/__main__.py", "print('hi')\n");
	fixture_write(&fx, "scripts/setup.py", "from setuptools import setup\nsetup(\n    name=\"scripts\",\n)\n");
	fixture_write(&fx, "scripts/main.py", "print('hi')\n");
	fixture_make_folder(&fx, "scripts/tests");
	fixture_write(&fx, "bare/pyproject.toml", "[project]\nname = \"bare\"\n");

	const dd_block* found = fixture_detect(&fx, true, "Windows");
	rt_test_expect_equal_size(run, 2, project_count(found), lit("a package with nothing to run or test is not listed"));
	rt_project p[2];
	read_projects(found, p, 2);
	expect_project(run, &p[0], lit("Python"), lit("scripts"), lit("Python \xC2\xB7 main.py"), lit("python main.py"),
	               lit(""), lit("python -m pytest"));
	expect_project(run, &p[1], lit("Python"), lit("my-tool"), lit("Python \xC2\xB7 module"), lit("python -m my_tool"),
	               lit(""), lit("python -m pytest"));
	fixture_end(&fx);
}

static void should_order_projects_by_repository_and_path_within_the_depth_limit(rt_test_run* run)
{
	fixture fx;
	if (!fixture_begin(&fx, run)) return;
	dd_arena* arena = fx.arena;
	fixture_repository(&fx, "one", "one");
	fixture_repository(&fx, "two", "two");
	fixture_repository(&fx, "one/vendor/three", "three");
	static const char* const rels[] = {"one",         "one/b",         "one/a", "one/a/inner",     "one/a-z",
	                                   "one/a/1/2/3", "one/a/1/2/3/4", "two",   "one/vendor/three"};
	for (size_t i = 0; i < sizeof rels / sizeof rels[0]; ++i)
		fixture_put(&fx, text_of(arena, 2, lit(rels[i]), lit("/package.json")),
		            lit("{\"scripts\":{\"build\":\"tsc\"}}"));

	const dd_block* found = fixture_detect(&fx, true, "Windows");
	const size_t count = project_count(found);
	ld_string_buf order = ld_string_buf_make(dd_arena_bytes(arena, PROJECTS_TEXT_MAX));
	for (size_t i = 0; i < count; ++i)
	{
		rt_project p;
		(void)rt_projects_block_at(found, i, &p);
		ld_string_buf_add(&order, p.repository);
		ld_string_buf_add(&order, lit(":"));
		ld_string_buf_add(&order, rt_path_leaf(p.folder));
		ld_string_buf_add(&order, lit("@"));
		ld_string_buf_add_u64(&order, (uint64_t)p.depth);
		ld_string_buf_add(&order, lit(" "));
	}
	rt_test_expect_equal_string(
		run, lit("one:one@0 one:a@1 one:3@4 one:inner@2 one:a-z@1 one:b@1 two:two@0 three:three@0 "),
		ld_string_buf_text(&order),
		lit("repositories in order, each root first and its folders below it before their siblings"));
	fixture_end(&fx);
}

static void should_enter_the_visual_studio_environment_in_powershell(rt_test_run* run)
{
	fixture fx;
	if (!fixture_begin(&fx, run)) return;
	dd_arena* arena = fx.arena;
	fixture_write(&fx, "CMakePresets.json", arm64_presets);
	const dd_block* block = fixture_detect(&fx, true, "Windows");

	// rt_projects_command reads the newest detection and the Visual Studio found in the session, so both are set for the call.
	rt_app* app = rt_state();
	const dd_block* saved_block = app->projects.block;
	const size_t saved_count = app->projects.count;
	const dd_string saved_vs = app->cmake.vs_install;
	const dd_string vs = lit("C:\\Program Files\\Microsoft Visual Studio\\18\\Enterprise");
	app->projects.block = block;
	app->projects.count = project_count(block);
	app->cmake.vs_install = vs;
	dd_string command = ld_string_make(NULL, 0);
	(void)rt_projects_command(0, RT_PROJECT_BUILD, arena, &command);
	app->projects.block = saved_block;
	app->projects.count = saved_count;
	app->cmake.vs_install = saved_vs;

	const dd_string build = lit("cmake --preset debug; if ($LASTEXITCODE -eq 0) { cmake --build --preset debug }");
	const dd_string prefix =
		text_of(arena, 5, lit("Import-Module '"), vs,
	            lit("\\Common7\\Tools\\Microsoft.VisualStudio.DevShell.dll'; Enter-VsDevShell -VsInstallPath '"), vs,
	            lit("' -SkipAutomaticLocation -DevCmdArguments '-arch=arm64 -host_arch=x64'; "));
	// The prefix is added only on Windows, the host rt_projects_command checks; elsewhere the command is returned as it is.
	const dd_string expected = rt_host_is_windows() ? text_of(arena, 2, prefix, build) : build;
	rt_test_expect_equal_string(run, expected, command, lit("the developer shell's module, then its environment"));
	fixture_end(&fx);
}

static dd_status projects_post(void* ctx, uint64_t token, int64_t value)
{
	if (token == RT_POST_JOB_DONE && value == RT_JOB_PROJECTS) sys_event_set((sys_event*)ctx);
	return DD_OK;
}

// A detection still running when the folder closes read the folder that was: it arrives as the newest, and is dropped.
static void should_not_show_the_projects_of_a_closed_folder(rt_test_run* run)
{
	rt_app* app = rt_state();
	fixture fx;
	if (!rt_test_expect_true(run, app->workspace.repo_count == 0, lit("no repository is open")) ||
	    !fixture_begin(&fx, run))
		return;
	sys_event delivered;
	if (!rt_test_expect_true(run, sys_event_init(&delivered, false, false, NULL) == DD_OK,
	                         lit("the delivery event starts")))
		return;
	const rt_seams saved = *rt_seams_get();
	rt_seams seams = saved;
	seams.ctx = &delivered;
	seams.post = projects_post;
	rt_seams_set(&seams);
	const dd_string saved_root = app->workspace.root;
	const dd_block* saved_block = app->projects.block;
	const size_t saved_count = app->projects.count;
	app->projects.block = NULL;
	app->projects.count = 0;
	const bool started = rt_jobs_start(&app->jobs, 1, NULL) == DD_OK;
	rt_test_expect_true(run, started, lit("the scheduler starts"));
	if (started)
	{
		app->workspace.root = fx.base;
		const bool queued = rt_projects_detect() == DD_OK;
		app->workspace.root = ld_string_make(NULL, 0);
		rt_test_expect_true(run, queued && rt_projects_detect() == DD_OK && rt_state()->projects.block == NULL,
		                    lit("the folder is detected, and closing it clears its projects"));
		const bool arrived = sys_event_wait(&delivered, 5000) == DD_OK;
		rt_test_expect_true(run, arrived, lit("the detection delivers"));
		if (arrived) rt_on_job_done(RT_JOB_PROJECTS);
		rt_test_expect_true(run, rt_state()->projects.block == NULL,
		                    lit("the closed folder's projects do not come back"));
		rt_jobs_stop(&app->jobs);
	}
	rt_block_free(app->projects.block);
	app->projects.block = saved_block;
	app->projects.count = saved_count;
	app->workspace.root = saved_root;
	rt_seams_set(&saved);
	sys_event_destroy(&delivered);
	fixture_end(&fx);
}

static void should_run_a_repository_through_its_dd_script_case(dd_test* t)
{
	rt_test_case(t, should_run_a_repository_through_its_dd_script);
}

static void should_not_list_a_cmake_subdirectory_as_a_project_case(dd_test* t)
{
	rt_test_case(t, should_not_list_a_cmake_subdirectory_as_a_project);
}

static void should_build_test_and_run_a_cmake_preset_case(dd_test* t)
{
	rt_test_case(t, should_build_test_and_run_a_cmake_preset);
}

static void should_quote_what_holds_a_space_case(dd_test* t)
{
	rt_test_case(t, should_quote_what_holds_a_space);
}

static void should_read_just_recipes_and_make_targets_case(dd_test* t)
{
	rt_test_case(t, should_read_just_recipes_and_make_targets);
}

static void should_run_a_cargo_binary_and_build_a_library_case(dd_test* t)
{
	rt_test_case(t, should_run_a_cargo_binary_and_build_a_library);
}

static void should_list_a_cargo_workspace_and_its_binaries_case(dd_test* t)
{
	rt_test_case(t, should_list_a_cargo_workspace_and_its_binaries);
}

static void should_list_a_dotnet_solution_its_apps_and_tests_case(dd_test* t)
{
	rt_test_case(t, should_list_a_dotnet_solution_its_apps_and_tests);
}

static void should_run_node_scripts_with_the_package_manager_case(dd_test* t)
{
	rt_test_case(t, should_run_node_scripts_with_the_package_manager);
}

static void should_run_a_python_package_as_a_module_case(dd_test* t)
{
	rt_test_case(t, should_run_a_python_package_as_a_module);
}

static void should_order_projects_by_repository_and_path_within_the_depth_limit_case(dd_test* t)
{
	rt_test_case(t, should_order_projects_by_repository_and_path_within_the_depth_limit);
}

static void should_enter_the_visual_studio_environment_in_powershell_case(dd_test* t)
{
	rt_test_case(t, should_enter_the_visual_studio_environment_in_powershell);
}

static void should_not_show_the_projects_of_a_closed_folder_case(dd_test* t)
{
	rt_test_case(t, should_not_show_the_projects_of_a_closed_folder);
}

static const dd_test_case cases[] = {
	{"should_run_a_repository_through_its_dd_script", should_run_a_repository_through_its_dd_script_case},
	{"should_not_list_a_cmake_subdirectory_as_a_project", should_not_list_a_cmake_subdirectory_as_a_project_case},
	{"should_build_test_and_run_a_cmake_preset", should_build_test_and_run_a_cmake_preset_case},
	{"should_quote_what_holds_a_space", should_quote_what_holds_a_space_case},
	{"should_read_just_recipes_and_make_targets", should_read_just_recipes_and_make_targets_case},
	{"should_run_a_cargo_binary_and_build_a_library", should_run_a_cargo_binary_and_build_a_library_case},
	{"should_list_a_cargo_workspace_and_its_binaries", should_list_a_cargo_workspace_and_its_binaries_case},
	{"should_list_a_dotnet_solution_its_apps_and_tests", should_list_a_dotnet_solution_its_apps_and_tests_case},
	{"should_run_node_scripts_with_the_package_manager", should_run_node_scripts_with_the_package_manager_case},
	{"should_run_a_python_package_as_a_module", should_run_a_python_package_as_a_module_case},
	{"should_order_projects_by_repository_and_path_within_the_depth_limit", should_order_projects_by_repository_and_path_within_the_depth_limit_case},
	{"should_enter_the_visual_studio_environment_in_powershell", should_enter_the_visual_studio_environment_in_powershell_case},
	{"should_not_show_the_projects_of_a_closed_folder", should_not_show_the_projects_of_a_closed_folder_case},
};

const dd_test_suite rt_projects_suite = {"projects", cases, sizeof cases / sizeof cases[0]};
