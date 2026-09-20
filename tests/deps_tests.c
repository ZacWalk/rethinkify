// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Owner: WP6. The tests of rt_deps.c: the dependency cases of tests_projects.cpp (manifests, added dependencies, registry URLs,
// registry answers and verdicts).

#include "rt_deps.h"

#include "rt_test_support.h"

#include "rt_code.h"

#include <stdio.h>
#include <string.h>

// The listing the C++ tests compare: "eco:name version @line; " for each dependency.
static dd_string listing(rt_test_run* run, const rt_dependency* items, size_t count)
{
	ld_string_buf out = ld_string_buf_make(dd_arena_bytes(rt_test_arena(run), 4096));
	for (size_t i = 0; i < count; ++i)
	{
		ld_string_buf_add(&out, rt_deps_ecosystem_name(items[i].ecosystem));
		ld_string_buf_add(&out, dd_string_cstr(":"));
		ld_string_buf_add(&out, items[i].name);
		ld_string_buf_add(&out, dd_string_cstr(" "));
		ld_string_buf_add(&out, items[i].version);
		ld_string_buf_add(&out, dd_string_cstr(" @"));
		ld_string_buf_add_u64(&out, (uint64_t)items[i].line);
		ld_string_buf_add(&out, dd_string_cstr("; "));
	}
	return ld_string_buf_text(&out);
}

// Reads a manifest and writes its listing to out; false when the read fails.
static bool read_listing(rt_test_run* run, dd_string file_name, dd_string text, dd_string* out)
{
	fprintf(stderr, "TRACE read %.*s\n", (int32_t)file_name.len, (const char*)file_name.p);
	const rt_dependency* items = NULL;
	size_t count = 0;
	if (!rt_test_expect_true(run, rt_deps_read(file_name, text, rt_test_arena(run), &items, &count) == DD_OK,
	                         dd_string_cstr("the manifest reads")))
		return false;
	*out = listing(run, items, count);
	return true;
}

// Reads the dependencies a change adds and writes their listing to out; false when the read fails.
static bool added_listing(rt_test_run* run, dd_string file_name, dd_string baseline, dd_string current, dd_string* out)
{
	const rt_dependency* items = NULL;
	size_t count = 0;
	if (!rt_test_expect_true(run, rt_deps_added(file_name, baseline, current, rt_test_arena(run), &items, &count) == DD_OK,
	                         dd_string_cstr("the change reads")))
		return false;
	*out = listing(run, items, count);
	return true;
}

static void should_read_cargo_dependencies_but_not_local_ones(rt_test_run* run)
{
	const dd_string cargo = dd_string_cstr(
	    "[package]\n"
	    "name = \"demo\"\n"
	    "version = \"0.1.0\"\n"
	    "\n"
	    "[dependencies]\n"
	    "serde = { version = \"1.0\", features = [\"derive\"] }\n"
	    "anyhow = \"1\"\n"
	    "local-util = { path = \"../util\" }\n"
	    "renamed = { package = \"real-crate\", version = \"2\" }\n"
	    "git-dep = { git = \"https://github.com/x/y\", branch = \"main\" }\n"
	    "tokio.version = \"1.37\"\n"
	    "tokio.features = [\"full\"]\n"
	    "\n"
	    "[dev-dependencies]\n"
	    "proptest = \"1.4\"\n"
	    "\n"
	    "[target.'cfg(windows)'.dependencies]\n"
	    "windows-sys = { version = \"0.52\", features = [\n"
	    "    \"Win32_Foundation\",\n"
	    "] }\n"
	    "\n"
	    "[dependencies.regex]\n"
	    "version = \"1.10\"\n"
	    "\n"
	    "[dependencies.inner]\n"
	    "path = \"inner\"\n"
	    "\n"
	    "[workspace.dependencies]\n"
	    "log = \"0.4\"\n");
	dd_string found = {0};
	if (read_listing(run, dd_string_cstr("Cargo.toml"), cargo, &found))
		rt_test_expect_equal_string(
		    run,
		    dd_string_cstr("crates.io:serde 1.0 @5; crates.io:anyhow 1 @6; crates.io:real-crate 2 @8; crates.io:git-dep  @9; "
		                   "crates.io:tokio 1.37 @10; crates.io:proptest 1.4 @14; crates.io:windows-sys 0.52 @17; "
		                   "crates.io:regex 1.10 @21; crates.io:log 0.4 @28; "),
		    found, dd_string_cstr("Cargo.toml"));
}

static void should_read_package_json_dependencies_but_not_local_ones(rt_test_run* run)
{
	const dd_string package = dd_string_cstr(
	    "{\n"
	    "  \"name\": \"web\",\n"
	    "  \"dependencies\": {\n"
	    "    \"react\": \"^18.2.0\",\n"
	    "    \"@scope/ui\": \"1.0.0\",\n"
	    "    \"local-lib\": \"file:../lib\",\n"
	    "    \"shared\": \"workspace:*\",\n"
	    "    \"alias\": \"npm:real-name@^2.0.0\"\n"
	    "  },\n"
	    "  \"devDependencies\": {\n"
	    "    \"react\": \"^18.2.0\",\n"
	    "    \"typescript\": \"~5.4.0\"\n"
	    "  }\n"
	    "}\n");
	dd_string found = {0};
	if (read_listing(run, dd_string_cstr("web/package.json"), package, &found))
		rt_test_expect_equal_string(run,
		                            dd_string_cstr("npm:react ^18.2.0 @3; npm:@scope/ui 1.0.0 @4; npm:real-name ^2.0.0 @7; "
		                                           "npm:react ^18.2.0 @10; npm:typescript ~5.4.0 @11; "),
		                            found, dd_string_cstr("package.json"));
}

static void should_read_nuget_references(rt_test_run* run)
{
	const dd_string project = dd_string_cstr(
	    "<Project Sdk=\"Microsoft.NET.Sdk\">\n"
	    "  <ItemGroup>\n"
	    "    <PackageReference Include=\"Newtonsoft.Json\" Version=\"13.0.3\" />\n"
	    "    <!-- <PackageReference Include=\"Commented.Out\" Version=\"1.0\" /> -->\n"
	    "    <PackageReference Include=\"Serilog\">\n"
	    "      <Version>3.1.1</Version>\n"
	    "    </PackageReference>\n"
	    "    <PackageReference Update=\"Updated.Elsewhere\" Version=\"2.0\" />\n"
	    "    <ProjectReference Include=\"..\\Lib\\Lib.csproj\" />\n"
	    "  </ItemGroup>\n"
	    "</Project>\n");
	const dd_string props = dd_string_cstr(
	    "<Project>\n  <ItemGroup>\n    <PackageVersion Include=\"xunit\" Version=\"2.9.0\" />\n");
	const dd_string config = dd_string_cstr(
	    "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n<packages>\n  <package id=\"NUnit\" version=\"3.14.0\" "
	    "targetFramework=\"net48\" />\n</packages>\n");
	dd_string found = {0};
	if (read_listing(run, dd_string_cstr("App.csproj"), project, &found))
		rt_test_expect_equal_string(run, dd_string_cstr("NuGet:Newtonsoft.Json 13.0.3 @2; NuGet:Serilog 3.1.1 @4; "), found,
		                            dd_string_cstr("csproj"));
	if (read_listing(run, dd_string_cstr("Directory.Packages.props"), props, &found))
		rt_test_expect_equal_string(run, dd_string_cstr("NuGet:xunit 2.9.0 @2; "), found,
		                            dd_string_cstr("central package versions"));
	if (read_listing(run, dd_string_cstr("packages.config"), config, &found))
		rt_test_expect_equal_string(run, dd_string_cstr("NuGet:NUnit 3.14.0 @2; "), found, dd_string_cstr("packages.config"));
}

static void should_read_python_requirements_and_pyproject(rt_test_run* run)
{
	const dd_string requirements = dd_string_cstr(
	    "# tools\n"
	    "-r requirements.txt\n"
	    "requests==2.31.0\n"
	    "Django>=4.2,<5 ; python_version >= \"3.10\"\n"
	    "uvicorn[standard]~=0.29\n"
	    "-e .\n"
	    "./local/pkg\n"
	    "git+https://github.com/x/y.git#egg=y\n"
	    "pkg @ https://example.com/pkg.whl\n"
	    "numpy  # pinned elsewhere\n"
	    "pytest==8.2.0 \\\n"
	    "    --hash=sha256:abc\n");
	const dd_string pyproject = dd_string_cstr(
	    "[project]\n"
	    "name = \"tool\"\n"
	    "dependencies = [\n"
	    "    \"httpx>=0.27\",\n"
	    "    \"rich\",  # pretty\n"
	    "]\n"
	    "\n"
	    "[project.optional-dependencies]\n"
	    "dev = [\"black==24.4.0\"]\n"
	    "\n"
	    "[tool.poetry.dependencies]\n"
	    "python = \"^3.10\"\n"
	    "click = \"^8.1\"\n"
	    "mylocal = { path = \"../mylocal\" }\n");
	dd_string found = {0};
	if (read_listing(run, dd_string_cstr("requirements-dev.txt"), requirements, &found))
		rt_test_expect_equal_string(run,
		                            dd_string_cstr("PyPI:requests ==2.31.0 @2; PyPI:Django >=4.2,<5 @3; PyPI:uvicorn ~=0.29 @4; "
		                                           "PyPI:numpy  @9; PyPI:pytest ==8.2.0 @10; "),
		                            found, dd_string_cstr("requirements"));
	if (read_listing(run, dd_string_cstr("pyproject.toml"), pyproject, &found))
		rt_test_expect_equal_string(run,
		                            dd_string_cstr("PyPI:httpx >=0.27 @3; PyPI:rich  @4; PyPI:black ==24.4.0 @8; "
		                                           "PyPI:click ^8.1 @12; "),
		                            found, dd_string_cstr("pyproject.toml"));
}

static void should_read_vcpkg_cmake_and_dd_dependencies(rt_test_run* run)
{
	const dd_string vcpkg = dd_string_cstr(
	    "{\n"
	    "  \"name\": \"app\",\n"
	    "  \"dependencies\": [\n"
	    "    \"fmt\",\n"
	    "    { \"name\": \"spdlog\", \"version>=\": \"1.13.0\" }\n"
	    "  ]\n"
	    "}\n");
	const dd_string cmake = dd_string_cstr(
	    "include(FetchContent)\n"
	    "# FetchContent_Declare(commented GIT_REPOSITORY x)\n"
	    "find_package(Threads REQUIRED)\n"
	    "FetchContent_Declare(\n"
	    "  json\n"
	    "  GIT_REPOSITORY https://github.com/nlohmann/json.git\n"
	    "  GIT_TAG v3.11.3\n"
	    ")\n"
	    "externalproject_add(zlib URL https://zlib.net/zlib.tar.gz)\n");
	const dd_string dd = dd_string_cstr(
	    "{\n"
	    "  \"schema\": 1,\n"
	    "  \"dependencies\": {\n"
	    "    \"libdesktop\": {\n"
	    "      \"url\": \"https://github.com/ZacWalk/libdesktop.git\",\n"
	    "      \"commit\": \"ee2cd39\"\n"
	    "    }\n"
	    "  }\n"
	    "}\n");
	dd_string found = {0};
	if (read_listing(run, dd_string_cstr("vcpkg.json"), vcpkg, &found))
		rt_test_expect_equal_string(run, dd_string_cstr("vcpkg:fmt  @3; vcpkg:spdlog 1.13.0 @4; "), found,
		                            dd_string_cstr("vcpkg.json"));
	if (read_listing(run, dd_string_cstr("CMakeLists.txt"), cmake, &found))
		rt_test_expect_equal_string(run, dd_string_cstr("CMake:json v3.11.3 @4; CMake:zlib  @8; "), found,
		                            dd_string_cstr("CMakeLists.txt"));
	if (read_listing(run, dd_string_cstr("cmake/dd-dependencies.json"), dd, &found))
		rt_test_expect_equal_string(run, dd_string_cstr("dd:libdesktop ee2cd39 @3; "), found,
		                            dd_string_cstr("dd-dependencies.json"));
	rt_test_expect_true(run,
	                    rt_deps_is_manifest(dd_string_cstr("requirements-dev.txt")) &&
	                        rt_deps_is_manifest(dd_string_cstr("cmake/deps.cmake")) &&
	                        !rt_deps_is_manifest(dd_string_cstr("README.md")),
	                    dd_string_cstr("which files are read"));
}

static void should_find_only_the_dependencies_a_change_adds(rt_test_run* run)
{
	dd_string found = {0};
	if (added_listing(run, dd_string_cstr("Cargo.toml"), dd_string_cstr("[dependencies]\nserde = \"1.0\"\n"),
	                  dd_string_cstr("[dependencies]\nserde = \"1.0.200\"\nrand = \"0.8\"\n"), &found))
		rt_test_expect_equal_string(run, dd_string_cstr("crates.io:rand 0.8 @2; "), found,
		                            dd_string_cstr("a new version is not a new dependency"));
	if (added_listing(run, dd_string_cstr("requirements.txt"), dd_string_cstr("Requests==2.0\nzope_interface\n"),
	                  dd_string_cstr("requests==2.1\nZope.Interface>=5\nflask\n"), &found))
		rt_test_expect_equal_string(run, dd_string_cstr("PyPI:flask  @2; "), found,
		                            dd_string_cstr("PyPI folds case and separators"));
	if (added_listing(run, dd_string_cstr("App.csproj"),
	                  dd_string_cstr("<PackageReference Include=\"Newtonsoft.Json\" Version=\"13.0.1\" />\n"),
	                  dd_string_cstr("<PackageReference Include=\"newtonsoft.json\" Version=\"13.0.3\" />\n"
	                                 "<PackageReference Include=\"Serilog\" Version=\"1.0\" />\n"),
	                  &found))
		rt_test_expect_equal_string(run, dd_string_cstr("NuGet:Serilog 1.0 @1; "), found, dd_string_cstr("NuGet folds case"));
}

// The registry URL of a name, which is empty where the ecosystem holds none.
static dd_string url_of(rt_test_run* run, rt_deps_ecosystem ecosystem, dd_string name)
{
	fprintf(stderr, "TRACE url %.*s\n", (int32_t)name.len, (const char*)name.p);
	dd_string url = {0};
	rt_test_expect_true(run, rt_deps_registry_url(ecosystem, name, rt_test_arena(run), &url) == DD_OK,
	                    dd_string_cstr("the url is made"));
	return url;
}

static void should_name_each_registry_url(rt_test_run* run)
{
	rt_test_expect_equal_string(run, dd_string_cstr("https://crates.io/api/v1/crates/serde"),
	                            url_of(run, RT_DEPS_CRATES, dd_string_cstr("serde")), dd_string_cstr("crates.io"));
	rt_test_expect_equal_string(run, dd_string_cstr("https://registry.npmjs.org/@types%2Fnode"),
	                            url_of(run, RT_DEPS_NPM, dd_string_cstr("@types/node")), dd_string_cstr("a scoped npm name escapes its slash"));
	rt_test_expect_equal_string(run, dd_string_cstr("https://pypi.org/pypi/requests/json"),
	                            url_of(run, RT_DEPS_PYPI, dd_string_cstr("requests")), dd_string_cstr("PyPI"));
	rt_test_expect_equal_string(run, dd_string_cstr("https://api.nuget.org/v3-flatcontainer/newtonsoft.json/index.json"),
	                            url_of(run, RT_DEPS_NUGET, dd_string_cstr("Newtonsoft.Json")),
	                            dd_string_cstr("NuGet's names are lower case"));
	rt_test_expect_equal_string(run, dd_string_cstr(""), url_of(run, RT_DEPS_CRATES, dd_string_cstr("../admin")),
	                            dd_string_cstr("no name reaches another path"));
	rt_test_expect_equal_string(run, dd_string_cstr(""), url_of(run, RT_DEPS_NPM, dd_string_cstr("a b?x")),
	                            dd_string_cstr("no name adds a query"));
	rt_test_expect_equal_string(run, dd_string_cstr(""), url_of(run, RT_DEPS_VCPKG, dd_string_cstr("fmt")),
	                            dd_string_cstr("vcpkg has no registry to ask"));
	rt_test_expect_true(run, !rt_deps_can_check_online(RT_DEPS_CMAKE), dd_string_cstr("CMake content is not checked"));
}

static void should_read_what_each_registry_answers(rt_test_run* run)
{
	// The day of an ISO date is the day the conversion of the Unix time gives
	rt_test_expect_equal_i64(run, rt_code_unix_to_day(1418256000), rt_deps_iso_day(dd_string_cstr("2014-12-11T19:04:38.040Z")),
	                         dd_string_cstr("an ISO date's day"));
	rt_test_expect_equal_i64(run, 0, rt_deps_iso_day(dd_string_cstr("2014-13-01")), dd_string_cstr("no thirteenth month"));
	rt_test_expect_equal_i64(run, 0, rt_deps_iso_day(dd_string_cstr("yesterday")), dd_string_cstr("no date"));

	rt_dep_verdict crate;
	rt_test_expect_true(run,
	                    rt_deps_parse_registry(RT_DEPS_CRATES, 200,
	                                           dd_string_cstr("{\"crate\":{\"id\":\"serde\",\"name\":\"serde\","
	                                                          "\"created_at\":\"2014-12-05T20:20:39.487502+00:00\","
	                                                          "\"downloads\":512345678}}"),
	                                           rt_test_arena(run), &crate) == DD_OK,
	                    dd_string_cstr("crates.io's answer reads"));
	rt_test_expect_true(run, crate.checked && crate.exists, dd_string_cstr("crates.io knows serde"));
	rt_test_expect_equal_i64(run, rt_code_unix_to_day(1417737600), crate.created_day, dd_string_cstr("crate created"));
	rt_test_expect_equal_i64(run, 512345678, crate.downloads, dd_string_cstr("crate downloads"));

	rt_dep_verdict npm;
	rt_deps_parse_registry(RT_DEPS_NPM, 200,
	                       dd_string_cstr("{\"name\":\"left-pad\",\"time\":{\"created\":\"2014-03-14T01:18:58.209Z\","
	                                      "\"1.0.0\":\"2014-03-14T01:18:58.209Z\"},\"versions\":{\"1.0.0\":{}}}"),
	                       rt_test_arena(run), &npm);
	rt_test_expect_true(run, npm.checked && npm.exists && npm.downloads == -1,
	                    dd_string_cstr("npm knows left-pad, not its downloads"));
	rt_test_expect_equal_i64(run, rt_code_unix_to_day(1394755200), npm.created_day, dd_string_cstr("package created"));

	rt_dep_verdict gone;
	rt_deps_parse_registry(RT_DEPS_NPM, 200,
	                       dd_string_cstr("{\"name\":\"gone\",\"time\":{\"created\":\"2020-01-01T00:00:00Z\",\"unpublished\":{}}}"),
	                       rt_test_arena(run), &gone);
	rt_test_expect_true(run, gone.checked && !gone.exists, dd_string_cstr("an unpublished package is not there to install"));

	rt_dep_verdict pypi;
	rt_deps_parse_registry(RT_DEPS_PYPI, 200,
	                       dd_string_cstr("{\"info\":{\"name\":\"x\"},\"releases\":{\"0.2\":[{\"upload_time\":\"2011-07-10T22:01:44\"}],"
	                                      "\"0.1\":[{\"upload_time\":\"2010-02-08T00:00:00\"},{\"upload_time\":\"2010-02-07T03:11:00\"}],"
	                                      "\"0.0\":[]}}"),
	                       rt_test_arena(run), &pypi);
	rt_test_expect_true(run, pypi.checked && pypi.exists, dd_string_cstr("PyPI knows the project"));
	rt_test_expect_equal_i64(run, rt_code_unix_to_day(1265500800), pypi.created_day, dd_string_cstr("its first upload"));

	rt_dep_verdict nuget;
	rt_deps_parse_registry(RT_DEPS_NUGET, 200, dd_string_cstr("{\"versions\":[\"1.0.0\",\"13.0.3\"]}"), rt_test_arena(run), &nuget);
	rt_test_expect_true(run, nuget.checked && nuget.exists && nuget.created_day == 0, dd_string_cstr("NuGet knows the package"));

	rt_dep_verdict missing;
	rt_deps_parse_registry(RT_DEPS_CRATES, 404, dd_string_cstr("{\"errors\":[{\"detail\":\"Not Found\"}]}"), rt_test_arena(run),
	                       &missing);
	rt_test_expect_true(run, missing.checked && !missing.exists && missing.error.len == 0,
	                    dd_string_cstr("404 is an answer: no such name"));

	rt_dep_verdict failed;
	rt_deps_parse_registry(RT_DEPS_PYPI, 500, dd_string_cstr("Internal Server Error"), rt_test_arena(run), &failed);
	rt_test_expect_true(run, !failed.checked && !failed.exists, dd_string_cstr("500 is no answer"));
	rt_test_expect_equal_string(run, dd_string_cstr("HTTP 500"), failed.error, dd_string_cstr("why it could not be checked"));

	rt_dep_verdict none_answer;
	rt_deps_parse_registry(RT_DEPS_NPM, 0, dd_string_cstr(""), rt_test_arena(run), &none_answer);
	rt_test_expect_true(run, none_answer.error.len != 0, dd_string_cstr("a failed transfer says so"));
}

// A 200 whose body is not a JSON object - a sign-in page, say - is no package record, so it gives no verdict and says why.
static void should_not_take_a_200_answer_that_is_not_a_package_record(rt_test_run* run)
{
	const dd_string bodies[] = {
		DD_STR("<!doctype html><html><body>Sign in to continue</body></html>"),
		DD_STR("not json at all"),
		DD_STR("[\"an\",\"array\"]"),
	};
	for (size_t i = 0; i < sizeof bodies / sizeof bodies[0]; ++i)
	{
		rt_dep_verdict answer;
		rt_test_expect_true(run,
		                    rt_deps_parse_registry(RT_DEPS_NPM, 200, bodies[i], rt_test_arena(run), &answer) == DD_OK,
		                    dd_string_cstr("the answer is read"));
		rt_test_expect_true(run, !answer.checked && !answer.exists && answer.error.len != 0,
		                    dd_string_cstr("a 200 that is not a package record gives no verdict"));
	}
}

static void should_flag_a_package_that_is_new_or_little_used(rt_test_run* run)
{
	const uint32_t today = 160000;
	rt_dep_verdict v;
	memset(&v, 0, sizeof v);
	v.downloads = -1;
	rt_test_expect_true(run, !rt_deps_very_new(&v, today), dd_string_cstr("an unknown age is not new"));
	v.created_day = today - 3;
	rt_test_expect_true(run, rt_deps_very_new(&v, today), dd_string_cstr("three days old"));
	v.created_day = today - 45;
	rt_test_expect_true(run, !rt_deps_very_new(&v, today), dd_string_cstr("six weeks old"));
	v.created_day = today + 1;
	rt_test_expect_true(run, !rt_deps_very_new(&v, today), dd_string_cstr("a clock ahead of ours"));

	rt_test_expect_true(run, !rt_deps_little_used(&v), dd_string_cstr("unknown downloads"));
	v.downloads = 999;
	rt_test_expect_true(run, rt_deps_little_used(&v), dd_string_cstr("under a thousand downloads"));
	v.downloads = 1000;
	rt_test_expect_true(run, !rt_deps_little_used(&v), dd_string_cstr("a thousand downloads"));
}

static void should_read_cargo_dependencies_but_not_local_ones_case(dd_test* t)
{
	rt_test_case(t, should_read_cargo_dependencies_but_not_local_ones);
}

static void should_read_package_json_dependencies_but_not_local_ones_case(dd_test* t)
{
	rt_test_case(t, should_read_package_json_dependencies_but_not_local_ones);
}

static void should_read_nuget_references_case(dd_test* t)
{
	rt_test_case(t, should_read_nuget_references);
}

static void should_read_python_requirements_and_pyproject_case(dd_test* t)
{
	rt_test_case(t, should_read_python_requirements_and_pyproject);
}

static void should_read_vcpkg_cmake_and_dd_dependencies_case(dd_test* t)
{
	rt_test_case(t, should_read_vcpkg_cmake_and_dd_dependencies);
}

static void should_find_only_the_dependencies_a_change_adds_case(dd_test* t)
{
	rt_test_case(t, should_find_only_the_dependencies_a_change_adds);
}

static void should_name_each_registry_url_case(dd_test* t)
{
	rt_test_case(t, should_name_each_registry_url);
}

static void should_read_what_each_registry_answers_case(dd_test* t)
{
	rt_test_case(t, should_read_what_each_registry_answers);
}

static void should_flag_a_package_that_is_new_or_little_used_case(dd_test* t)
{
	rt_test_case(t, should_flag_a_package_that_is_new_or_little_used);
}

static void should_not_take_a_200_answer_that_is_not_a_package_record_case(dd_test* t)
{
	rt_test_case(t, should_not_take_a_200_answer_that_is_not_a_package_record);
}

static const dd_test_case cases[] = {
	{"should_read_cargo_dependencies_but_not_local_ones", should_read_cargo_dependencies_but_not_local_ones_case},
	{"should_read_package_json_dependencies_but_not_local_ones", should_read_package_json_dependencies_but_not_local_ones_case},
	{"should_read_nuget_references", should_read_nuget_references_case},
	{"should_read_python_requirements_and_pyproject", should_read_python_requirements_and_pyproject_case},
	{"should_read_vcpkg_cmake_and_dd_dependencies", should_read_vcpkg_cmake_and_dd_dependencies_case},
	{"should_find_only_the_dependencies_a_change_adds", should_find_only_the_dependencies_a_change_adds_case},
	{"should_name_each_registry_url", should_name_each_registry_url_case},
	{"should_read_what_each_registry_answers", should_read_what_each_registry_answers_case},
	{"should_flag_a_package_that_is_new_or_little_used", should_flag_a_package_that_is_new_or_little_used_case},
	{"should_not_take_a_200_answer_that_is_not_a_package_record",
     should_not_take_a_200_answer_that_is_not_a_package_record_case},
};

const dd_test_suite rt_deps_suite = {"deps", cases, sizeof cases / sizeof cases[0]};
