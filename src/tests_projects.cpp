// tests_projects.cpp — Unit tests for the projects a folder holds and their console command lines, and for the
// dependencies a change adds to a manifest and what each registry answers about them

#include "pch.h"
#include "projects.h"
#include "deps.h"
#include "test.h"
#include "libdesktop/platform/test_support.h"

namespace
{
	using projects::shell;

	constexpr auto npos = std::string_view::npos;

	std::string native(std::string text)
	{
		if constexpr (core::windows_path_semantics) std::ranges::replace(text, '/', '\\');
		return text;
	}

	std::string read_file(const core::file_path& path)
	{
		const auto handle = platform::open_file(path, platform::file_open_mode::read);
		if (!handle) return {};
		std::string text(static_cast<size_t>(handle->size()), '\0');
		text.resize(static_cast<size_t>(handle->read(reinterpret_cast<uint8_t*>(text.data()), text.size())));
		return text;
	}

	bool file_or_folder_exists(const core::file_path& path)
	{
		return platform::exists(path) || platform::exists(core::folder_path{path.str()});
	}

	// One run folder for every fixture, as making one first sweeps the shared temp folder for those killed runs left
	platform::test::temp_files& run_files()
	{
		static platform::test::temp_files files;
		return files;
	}

	// Real files laid out as a test writes them, whose manifests detection is given as the folder index gives them
	class fixture
	{
		core::folder_path _base;
		std::vector<core::file_path> _manifests;
		std::vector<std::pair<core::file_path, std::string>> _repositories;

	public:
		fixture() : _base(run_files().next_folder("projects")) {}

		~fixture()
		{
			std::error_code ignored;
			std::filesystem::remove_all(platform::to_stream_path(_base), ignored);
		}

		fixture(const fixture&) = delete;
		fixture& operator=(const fixture&) = delete;

		[[nodiscard]] core::folder_path folder(const std::string_view rel) const
		{
			auto result = _base;
			for (size_t pos = 0; pos < rel.size();)
			{
				const auto slash = rel.find('/', pos);
				result = result.combine(rel.substr(pos, slash == npos ? npos : slash - pos));
				pos = slash == npos ? rel.size() : slash + 1;
			}
			return result;
		}

		[[nodiscard]] core::file_path path(const std::string_view rel) const
		{
			const auto slash = rel.rfind('/');
			return slash == npos ? _base.combine_file(rel)
			                     : folder(rel.substr(0, slash)).combine_file(rel.substr(slash + 1));
		}

		void write(const std::string_view rel, const std::string_view text = "\n")
		{
			const auto p = path(rel);
			std::filesystem::create_directories(platform::to_stream_path(p).parent_path());
			const auto handle = platform::open_file(p, platform::file_open_mode::create);
			should::is_equal_true(handle != nullptr, "fixture file created");
			(void)handle->write(reinterpret_cast<const uint8_t*>(text.data()), text.size());
			if (projects::is_manifest_name(p.name().sv())) _manifests.push_back(p);
		}

		void make_folder(const std::string_view rel) const
		{
			std::filesystem::create_directories(platform::to_stream_path(folder(rel)));
		}

		void repository(const std::string_view rel, std::string name)
		{
			_repositories.emplace_back(core::file_path{folder(rel).text().sv()}, std::move(name));
		}

		[[nodiscard]] std::vector<projects::project> detect(const shell sh = shell::powershell,
		                                                    const std::string_view host = "Windows") const
		{
			projects::detect_input in;
			if (_repositories.empty())
			{
				in.repositories.emplace_back(_base.text().sv());
				in.repository_names.emplace_back("repo");
			}
			for (const auto& [root, name] : _repositories)
			{
				in.repositories.push_back(root);
				in.repository_names.push_back(name);
			}
			in.manifests = _manifests;
			in.sh = sh;
			in.host = host;
			return projects::detect(in, read_file, file_or_folder_exists);
		}

		// A CMake File API reply naming these executables, as CMake writes one when it configures
		void write_file_api_reply(const std::string_view binary_dir,
		                          const std::initializer_list<std::string_view> executables)
		{
			const auto reply = std::format("{}/.cmake/api/v1/reply", binary_dir);
			std::string targets;
			for (const auto name : executables)
			{
				if (!targets.empty()) targets += ',';
				targets += std::format(R"({{"name":"{}","jsonFile":"target-{}.json"}})", name, name);
				write(std::format("{}/target-{}.json", reply, name),
				      std::format(R"({{"name":"{}","type":"EXECUTABLE","paths":{{"source":".","build":"."}},)"
				                  R"("artifacts":[{{"path":"{}.exe"}}]}})",
				                  name, name));
			}
			write(std::format("{}/index-2026-12-11T00-00-00-0001.json", reply),
			      R"({"objects":[{"kind":"codemodel","jsonFile":"codemodel-v2-test.json"}]})");
			write(std::format("{}/codemodel-v2-test.json", reply),
			      std::format(R"({{"configurations":[{{"name":"Debug","targets":[{}]}}]}})", targets));
		}
	};

	void should_have(const projects::project& p, const std::string_view kind, const std::string_view name,
	                 const std::string_view detail, const std::string_view run, const std::string_view build,
	                 const std::string_view test)
	{
		should::is_equal(kind, projects::kind_name(p.type), std::format("{} kind", name));
		should::is_equal(name, p.name, "name");
		should::is_equal(detail, p.detail, std::format("{} detail", name));
		should::is_equal(run, p.run, std::format("{} run", name));
		should::is_equal(build, p.build, std::format("{} build", name));
		should::is_equal(test, p.test, std::format("{} test", name));
	}

	// clang-format off
	constexpr std::string_view demo_presets = R"json({
		"version": 3,
		"configurePresets": [
			{
				"name": "debug",
				"displayName": "Debug",
				"generator": "Ninja",
				"binaryDir": "${sourceDir}/build/${presetName}",
				"architecture": { "value": "x64", "strategy": "external" },
				"cacheVariables": { "CMAKE_BUILD_TYPE": "Debug", "CMAKE_CXX_COMPILER": "cl" }
			}
		],
		"buildPresets": [ { "name": "debug", "configurePreset": "debug" } ],
		"testPresets": [ { "name": "debug", "configurePreset": "debug" } ]
	})json";
	// clang-format on
}

static void should_run_a_repository_through_its_dd_script()
{
	fixture fx;
	fx.write("dd.ps1");
	fx.write("dd");
	fx.write("CMakeLists.txt", "cmake_minimum_required(VERSION 3.21)\nproject(app)\n");
	fx.write("CMakePresets.json", demo_presets);
	const auto folder_name = std::string(fx.folder("").name().sv());

	const auto ps = fx.detect(shell::powershell);
	should::is_equal(size_t{1}, ps.size(), "dd and CMake in one folder are one project");
	should_have(ps[0], "dd", folder_name, "dd", "& .\\dd.ps1 run", "& .\\dd.ps1 build", "& .\\dd.ps1 test");
	should::is_equal("repo", ps[0].repository, "repository");
	should::is_equal(0, ps[0].depth, "depth");
	should::is_equal(false, ps[0].needs_msvc, "dd enters Visual Studio's environment itself");

	const auto sh = fx.detect(shell::sh, "Linux");
	should::is_equal(size_t{1}, sh.size(), "one project in sh");
	should_have(sh[0], "dd", folder_name, "dd", "./dd run", "./dd build", "./dd test");
}

static void should_not_list_a_cmake_subdirectory_as_a_project()
{
	fixture fx;
	fx.write("CMakeLists.txt",
	         "cmake_minimum_required(VERSION 3.21)\nproject(Outer LANGUAGES CXX)\nadd_subdirectory(lib)\n");
	fx.write("lib/CMakeLists.txt", "project (inner)\nadd_library(inner inner.cpp)\n");
	fx.write("lib/detail/CMakeLists.txt", "add_library(detail detail.cpp)\n");
	fx.write("rust/Cargo.toml", "[package]\nname = \"helper\"\n");
	fx.write("rust/src/main.rs", "fn main() {}\n");

	const auto found = fx.detect();
	should::is_equal(size_t{2}, found.size(), "the CMake root and the crate beside it");
	const auto bin = native("build/debug");
	const auto configure = std::format("cmake -S . -B {} -DCMAKE_BUILD_TYPE=Debug", bin);
	const auto build = std::format("cmake --build {} --config Debug", bin);
	should_have(
		found[0], "CMake", "Outer", "CMake · Debug", found[0].run,
		std::format("{}; if ($LASTEXITCODE -eq 0) {{ {} }}", configure, build),
		std::format(
			"{}; if ($LASTEXITCODE -eq 0) {{ {}; if ($LASTEXITCODE -eq 0) {{ ctest --test-dir {} -C Debug }} }}",
			configure, build, bin));
	should_have(found[1], "Cargo", "helper", "Cargo · binary", "cargo run", "cargo build", "cargo test");
	should::is_equal(1, found[1].depth, "the crate is a folder below the root");
}

static void should_build_test_and_run_a_cmake_preset()
{
	fixture fx;
	fx.write("CMakeLists.txt", "# project(commented)\nproject(demo VERSION 1.0)\n");
	fx.write("CMakePresets.json", demo_presets);

	const auto before = fx.detect();
	should::is_equal(size_t{1}, before.size(), "one CMake project");
	const std::string_view configure = "cmake --preset debug; if ($LASTEXITCODE -eq 0) { ";
	should_have(before[0], "CMake", "demo", "CMake · Debug",
	            std::format("{}cmake --build --preset debug; if ($LASTEXITCODE -eq 0) {{ Write-Host 'Built. The "
	                        "executable is not known until CMake has configured the project: Run again to launch "
	                        "it.' }} }}",
	                        configure),
	            std::format("{}cmake --build --preset debug }}", configure),
	            std::format("{}cmake --build --preset debug; if ($LASTEXITCODE -eq 0) {{ ctest --preset debug }} }}",
	                        configure));
	should::is_equal(true, before[0].needs_msvc, "Ninja with cl needs Visual Studio's environment");
	should::is_equal("x64", before[0].msvc_arch, "the preset's architecture");

	// Configured, with a File API reply that names a test executable beside the application
	fx.write("build/debug/CMakeCache.txt");
	fx.write_file_api_reply("build/debug", {"demo", "demo_tests"});
	const auto artifact = fx.folder("build/debug").combine_file("demo.exe").str();

	const auto after = fx.detect();
	should_have(after[0], "CMake", "demo", "CMake · Debug",
	            std::format("cmake --build --preset debug; if ($LASTEXITCODE -eq 0) {{ & {} }}",
	                        projects::powershell_quote(artifact)),
	            "cmake --build --preset debug",
	            "cmake --build --preset debug; if ($LASTEXITCODE -eq 0) { ctest --preset debug }");

	const auto posix = fx.detect(shell::sh, "Linux");
	should::is_equal(std::format("cmake --build --preset debug && {}", projects::sh_quote(artifact)), posix[0].run,
	                 "sh chains with &&");
	should::is_equal(false, posix[0].needs_msvc, "Linux has no Visual Studio environment");
	should::is_equal("", posix[0].msvc_arch, "no architecture without the environment");
}

static void should_quote_what_holds_a_space()
{
	fixture fx;
	fx.write("my app/CMakeLists.txt", "project(spaced)\n");
	// clang-format off
	fx.write("my app/CMakePresets.json", R"json({
		"version": 3,
		"configurePresets": [
			{
				"name": "dev",
				"generator": "Ninja",
				"binaryDir": "${sourceDir}/out dir",
				"cacheVariables": { "CMAKE_BUILD_TYPE": "Debug" }
			}
		]
	})json");
	// clang-format on
	fx.write("dotnet/My App.csproj", "<Project Sdk=\"Microsoft.NET.Sdk\">\n<PropertyGroup><OutputType>Exe</OutputType>"
	                                 "</PropertyGroup>\n</Project>\n");

	const auto found = fx.detect();
	should::is_equal(size_t{2}, found.size(), "a root with no manifest is not listed");
	should_have(found[0], ".NET", "My App", ".NET · Exe", "dotnet run --project 'My App.csproj'",
	            "dotnet build 'My App.csproj'", "");
	should::is_equal("cmake --preset dev; if ($LASTEXITCODE -eq 0) { cmake --build 'out dir' --config Debug }",
	                 found[1].build, "PowerShell build folder");
	should::is_equal(
		"cmake --preset dev && cmake --build 'out dir' --config Debug && ctest --test-dir 'out dir' -C Debug",
		fx.detect(shell::sh, "Linux")[1].test, "sh build folder");

	should::is_equal("'it''s'", projects::powershell_quote("it's"), "PowerShell doubles a quote");
	should::is_equal("'a\xE2\x80\x99\xE2\x80\x99s'", projects::powershell_quote("a\xE2\x80\x99s"),
	                 "PowerShell doubles a typographic quote");
	should::is_equal("'it'\\''s'", projects::sh_quote("it's"), "sh closes, escapes and reopens");
}

static void should_read_just_recipes_and_make_targets()
{
	fixture fx;
	// clang-format off
	fx.write("j/justfile",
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
	fx.write("k/Justfile",
		"run addr=\"localhost:8080\":\n"
		"    serve {{addr}}\n");
	fx.write("m/Makefile",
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
	fx.write("h/GNUmakefile",
		"help:\n"
		"\t@echo usage\n"
		"all: app\n"
		"test:\n"
		"\t./t\n");
	fx.write("h/lib/Makefile", "all:\n\tcc -c lib.c\n");
	fx.write("t/justfile", "fmt:\n    cargo fmt\n");
	fx.write("t/Cargo.toml", "[package]\nname = \"tool\"\n");
	fx.write("t/src/main.rs", "fn main() {}\n");
	// clang-format on

	const auto found = fx.detect();
	should::is_equal(size_t{5}, found.size(), "four scripts and a crate, and no recursive make's folder");
	should_have(found[0], "make", "h", "make · build, test", "", "make all", "make test");
	should_have(found[1], "just", "j", "just · build, test", "", "just build", "just test");
	should_have(found[2], "just", "k", "just · run", "just run", "", "");
	should_have(found[3], "make", "m", "make · run, build, test", "make run", "make", "make check");
	should_have(found[4], "Cargo", "tool", "Cargo · binary", "cargo run", "cargo build", "cargo test");
}

static void should_run_a_cargo_binary_and_build_a_library()
{
	fixture fx;
	// clang-format off
	fx.write("app/Cargo.toml",
		"[package]\n"
		"name = \"app\"\n"
		"description = \"\"\"\n"
		"[workspace]\n"
		"name = \"trap\"\n"
		"\"\"\"\n");
	fx.write("app/src/main.rs", "fn main() {}\n");
	fx.write("lib/Cargo.toml", "[package]\nname = \"lib-core\"\n\n[lib]\npath = \"src/lib.rs\"\n");
	fx.write("multi/Cargo.toml",
		"[package]\n"
		"name = \"multi\"\n"
		"\n"
		"[[bin]]\n"
		"name = \"first\"\n"
		"path = \"src/first.rs\"\n"
		"\n"
		"[[bin]]\n"
		"name = \"second\"\n");
	fx.write("named/Cargo.toml",
		"[package]\n"
		"name = \"named\"\n"
		"\n"
		"[[bin]]\n"
		"name = \"named-cli\"\n"
		"path = \"src/main.rs\"\n");
	fx.write("named/src/main.rs", "fn main() {}\n");
	// clang-format on

	const auto found = fx.detect();
	should::is_equal(size_t{4}, found.size(), "four crates");
	should_have(found[0], "Cargo", "app", "Cargo · binary", "cargo run", "cargo build", "cargo test");
	should_have(found[1], "Cargo", "lib-core", "Cargo · library", "", "cargo build", "cargo test");
	should_have(found[2], "Cargo", "multi", "Cargo · binary", "cargo run --bin first", "cargo build", "cargo test");
	should_have(found[3], "Cargo", "named", "Cargo · binary", "cargo run", "cargo build", "cargo test");
}

static void should_list_a_cargo_workspace_and_its_binaries()
{
	fixture fx;
	// clang-format off
	fx.write("Cargo.toml",
		"[workspace]\n"
		"members = [\n"
		"    \"crates/*\",\n"
		"]\n"
		"exclude = [\"crates/legacy\"]\n"
		"resolver = \"2\"\n");
	// clang-format on
	fx.write("crates/cli/Cargo.toml", "[package]\nname = \"cli\"\n");
	fx.write("crates/cli/src/main.rs", "fn main() {}\n");
	fx.write("crates/core/Cargo.toml", "[package]\nname = \"core\"\n");
	fx.write("crates/legacy/Cargo.toml", "[package]\nname = \"legacy\"\n");

	const auto found = fx.detect();
	should::is_equal(size_t{3}, found.size(), "a member library is not listed");
	should_have(found[0], "Cargo", std::string(fx.folder("").name().sv()), "Cargo workspace", "",
	            "cargo build --workspace", "cargo test --workspace");
	should_have(found[1], "Cargo", "cli", "Cargo · binary", "cargo run", "cargo build", "cargo test");
	should::is_equal(2, found[1].depth, "a member's depth");
	should_have(found[2], "Cargo", "legacy", "Cargo · library", "", "cargo build", "cargo test");
}

static void should_list_a_dotnet_solution_its_apps_and_tests()
{
	fixture fx;
	fx.repository("dotnet", "dotnet");
	fx.repository("lib", "lib");
	fx.write("dotnet/App.sln", "Microsoft Visual Studio Solution File, Format Version 12.00\n");
	fx.write("dotnet/src/App/App.csproj",
	         "<Project Sdk=\"Microsoft.NET.Sdk\">\n  <PropertyGroup>\n    <OutputType>Exe</OutputType>\n"
	         "  </PropertyGroup>\n</Project>\n");
	fx.write("dotnet/src/Lib/Lib.csproj", "<Project Sdk=\"Microsoft.NET.Sdk\">\n</Project>\n");
	fx.write("dotnet/tests/Checks/Checks.csproj",
	         "<Project Sdk=\"Microsoft.NET.Sdk\">\n  <ItemGroup>\n"
	         "    <PackageReference Include=\"Microsoft.NET.Test.Sdk\" Version=\"17.10.0\" />\n"
	         "  </ItemGroup>\n</Project>\n");
	fx.write("dotnet/web/Web.csproj", "<Project Sdk=\"Microsoft.NET.Sdk.Web\">\n</Project>\n");
	fx.write("lib/Only.csproj", "<Project Sdk=\"Microsoft.NET.Sdk\">\n</Project>\n");

	const auto found = fx.detect();
	should::is_equal(size_t{5}, found.size(), "a library beside others is not listed");
	should_have(found[0], ".NET", "App", ".NET · solution", "", "dotnet build 'App.sln'", "dotnet test 'App.sln'");
	should_have(found[1], ".NET", "App", ".NET · Exe", "dotnet run --project 'App.csproj'", "dotnet build 'App.csproj'",
	            "");
	should_have(found[2], ".NET", "Checks", ".NET · tests", "", "dotnet build 'Checks.csproj'",
	            "dotnet test 'Checks.csproj'");
	should_have(found[3], ".NET", "Web", ".NET · Exe", "dotnet run --project 'Web.csproj'", "dotnet build 'Web.csproj'",
	            "");
	should_have(found[4], ".NET", "Only", ".NET · library", "", "dotnet build 'Only.csproj'", "");
	should::is_equal("lib", found[4].repository, "the second repository's");
}

static void should_run_node_scripts_with_the_package_manager()
{
	fixture fx;
	// clang-format off
	fx.write("web/package.json", R"json({
		"name": "@acme/web",
		"scripts": {
			"dev": "vite",
			"build": "vite build",
			"test": "echo \"Error: no test specified\" && exit 1"
		}
	})json");
	// clang-format on
	fx.write("web/pnpm-lock.yaml", "lockfileVersion: '9.0'\n");
	fx.write("web/node_modules/dep/package.json", R"({"name":"dep","scripts":{"build":"tsc"}})");
	fx.write(".github/actions/act/package.json", R"({"name":"act","scripts":{"build":"ncc build"}})");
	fx.write("api/package.json", R"({"name":"api","scripts":{"start":"node server.js","test":"node --test"}})");
	fx.write("bunapp/package.json", R"({"scripts":{"dev":"bun --hot index.ts","test":"bun test"}})");
	fx.write("bunapp/bun.lock", "{}\n");
	fx.write("docs/package.json", R"({"name":"docs"})");

	const auto found = fx.detect();
	should::is_equal(size_t{3}, found.size(), "installed and hidden packages, and one with no scripts, are not listed");
	should_have(found[0], "Node", "api", "Node · npm", "npm start", "", "npm test");
	should_have(found[1], "Node", "bunapp", "Node · bun", "bun run dev", "", "bun run test");
	should_have(found[2], "Node", "@acme/web", "Node · pnpm", "pnpm dev", "pnpm build", "");
}

static void should_run_a_python_package_as_a_module()
{
	fixture fx;
	fx.write("tool/pyproject.toml",
	         "[project]\nname = \"my-tool\"\ndependencies = [\"rich\"]\n\n[tool.pytest.ini_options]\ntestpaths = "
	         "[\"tests\"]\n");
	fx.write("tool/src/my_tool/__main__.py", "print('hi')\n");
	fx.write("scripts/setup.py", "from setuptools import setup\nsetup(\n    name=\"scripts\",\n)\n");
	fx.write("scripts/main.py", "print('hi')\n");
	fx.make_folder("scripts/tests");
	fx.write("bare/pyproject.toml", "[project]\nname = \"bare\"\n");

	const auto found = fx.detect();
	should::is_equal(size_t{2}, found.size(), "a package with nothing to run or test is not listed");
	should_have(found[0], "Python", "scripts", "Python · main.py", "python main.py", "", "python -m pytest");
	should_have(found[1], "Python", "my-tool", "Python · module", "python -m my_tool", "", "python -m pytest");
}

static void should_order_projects_by_repository_and_path_within_the_depth_limit()
{
	fixture fx;
	fx.repository("one", "one");
	fx.repository("two", "two");
	fx.repository("one/vendor/three", "three");
	for (const auto rel :
	     {"one", "one/b", "one/a", "one/a/inner", "one/a-z", "one/a/1/2/3", "one/a/1/2/3/4", "two", "one/vendor/three"})
		fx.write(std::format("{}/package.json", rel), R"({"scripts":{"build":"tsc"}})");

	std::string order;
	for (const auto& p : fx.detect()) order += std::format("{}:{}@{} ", p.repository, p.folder.name().sv(), p.depth);
	should::is_equal("one:one@0 one:a@1 one:3@4 one:inner@2 one:a-z@1 one:b@1 two:two@0 three:three@0 ", order,
	                 "repositories in order, each root first and its folders below it before their siblings");
}

static void should_enter_the_visual_studio_environment_in_powershell()
{
	const core::file_path vs{R"(C:\Program Files\Microsoft Visual Studio\18\Enterprise)"};
	should::is_equal(std::format("Import-Module '{0}\\Common7\\Tools\\Microsoft.VisualStudio.DevShell.dll'; "
	                             "Enter-VsDevShell -VsInstallPath '{0}' -SkipAutomaticLocation -DevCmdArguments "
	                             "'-arch=arm64 -host_arch=x64'; ",
	                             vs.str()),
	                 projects::msvc_prefix(vs, "arm64"), "the developer shell's module, then its environment");
}

//
// Dependencies
//

static std::string listing(const std::vector<deps::dependency>& found)
{
	std::string out;
	for (const auto& d : found)
		out += std::format("{}:{} {} @{}; ", deps::ecosystem_name(d.eco), d.name, d.version, d.line);
	return out;
}

static void should_read_cargo_dependencies_but_not_local_ones()
{
	// clang-format off
	constexpr std::string_view cargo =
		"[package]\n"                                                       // 0
		"name = \"demo\"\n"
		"version = \"0.1.0\"\n"
		"\n"
		"[dependencies]\n"
		"serde = { version = \"1.0\", features = [\"derive\"] }\n"         // 5
		"anyhow = \"1\"\n"
		"local-util = { path = \"../util\" }\n"
		"renamed = { package = \"real-crate\", version = \"2\" }\n"
		"git-dep = { git = \"https://github.com/x/y\", branch = \"main\" }\n"
		"tokio.version = \"1.37\"\n"                                       // 10
		"tokio.features = [\"full\"]\n"
		"\n"
		"[dev-dependencies]\n"
		"proptest = \"1.4\"\n"
		"\n"                                                                // 15
		"[target.'cfg(windows)'.dependencies]\n"
		"windows-sys = { version = \"0.52\", features = [\n"
		"    \"Win32_Foundation\",\n"
		"] }\n"
		"\n"                                                                // 20
		"[dependencies.regex]\n"
		"version = \"1.10\"\n"
		"\n"
		"[dependencies.inner]\n"
		"path = \"inner\"\n"                                               // 25
		"\n"
		"[workspace.dependencies]\n"
		"log = \"0.4\"\n";
	// clang-format on
	should::is_equal("crates.io:serde 1.0 @5; crates.io:anyhow 1 @6; crates.io:real-crate 2 @8; crates.io:git-dep  @9; "
	                 "crates.io:tokio 1.37 @10; crates.io:proptest 1.4 @14; crates.io:windows-sys 0.52 @17; "
	                 "crates.io:regex 1.10 @21; crates.io:log 0.4 @28; ",
	                 listing(deps::read_dependencies("Cargo.toml", cargo)), "Cargo.toml");
}

static void should_read_package_json_dependencies_but_not_local_ones()
{
	// clang-format off
	constexpr std::string_view package =
		"{\n"
		"  \"name\": \"web\",\n"
		"  \"dependencies\": {\n"
		"    \"react\": \"^18.2.0\",\n"
		"    \"@scope/ui\": \"1.0.0\",\n"
		"    \"local-lib\": \"file:../lib\",\n"                            // 5
		"    \"shared\": \"workspace:*\",\n"
		"    \"alias\": \"npm:real-name@^2.0.0\"\n"
		"  },\n"
		"  \"devDependencies\": {\n"
		"    \"react\": \"^18.2.0\",\n"                                    // 10
		"    \"typescript\": \"~5.4.0\"\n"
		"  }\n"
		"}\n";
	// clang-format on
	should::is_equal("npm:react ^18.2.0 @3; npm:@scope/ui 1.0.0 @4; npm:real-name ^2.0.0 @7; npm:react ^18.2.0 @10; "
	                 "npm:typescript ~5.4.0 @11; ",
	                 listing(deps::read_dependencies("web/package.json", package)), "package.json");
}

static void should_read_nuget_references()
{
	// clang-format off
	constexpr std::string_view project =
		"<Project Sdk=\"Microsoft.NET.Sdk\">\n"
		"  <ItemGroup>\n"
		"    <PackageReference Include=\"Newtonsoft.Json\" Version=\"13.0.3\" />\n"
		"    <!-- <PackageReference Include=\"Commented.Out\" Version=\"1.0\" /> -->\n"
		"    <PackageReference Include=\"Serilog\">\n"
		"      <Version>3.1.1</Version>\n"                                 // 5
		"    </PackageReference>\n"
		"    <PackageReference Update=\"Updated.Elsewhere\" Version=\"2.0\" />\n"
		"    <ProjectReference Include=\"..\\Lib\\Lib.csproj\" />\n"
		"  </ItemGroup>\n"
		"</Project>\n";
	// clang-format on
	should::is_equal("NuGet:Newtonsoft.Json 13.0.3 @2; NuGet:Serilog 3.1.1 @4; ",
	                 listing(deps::read_dependencies("App.csproj", project)), "csproj");
	should::is_equal("NuGet:xunit 2.9.0 @2; ",
	                 listing(deps::read_dependencies(
						 "Directory.Packages.props",
						 "<Project>\n  <ItemGroup>\n    <PackageVersion Include=\"xunit\" Version=\"2.9.0\" />\n")),
	                 "central package versions");
	should::is_equal(
		"NuGet:NUnit 3.14.0 @2; ",
		listing(deps::read_dependencies("packages.config",
	                                    "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n<packages>\n  <package "
	                                    "id=\"NUnit\" version=\"3.14.0\" targetFramework=\"net48\" />\n</packages>\n")),
		"packages.config");
}

static void should_read_python_requirements_and_pyproject()
{
	// clang-format off
	constexpr std::string_view requirements =
		"# tools\n"
		"-r requirements.txt\n"
		"requests==2.31.0\n"
		"Django>=4.2,<5 ; python_version >= \"3.10\"\n"
		"uvicorn[standard]~=0.29\n"
		"-e .\n"                                                            // 5
		"./local/pkg\n"
		"git+https://github.com/x/y.git#egg=y\n"
		"pkg @ https://example.com/pkg.whl\n"
		"numpy  # pinned elsewhere\n"
		"pytest==8.2.0 \\\n"                                              // 10
		"    --hash=sha256:abc\n";
	constexpr std::string_view pyproject =
		"[project]\n"
		"name = \"tool\"\n"
		"dependencies = [\n"
		"    \"httpx>=0.27\",\n"
		"    \"rich\",  # pretty\n"
		"]\n"                                                               // 5
		"\n"
		"[project.optional-dependencies]\n"
		"dev = [\"black==24.4.0\"]\n"
		"\n"
		"[tool.poetry.dependencies]\n"                                      // 10
		"python = \"^3.10\"\n"
		"click = \"^8.1\"\n"
		"mylocal = { path = \"../mylocal\" }\n";
	// clang-format on
	should::is_equal("PyPI:requests ==2.31.0 @2; PyPI:Django >=4.2,<5 @3; PyPI:uvicorn ~=0.29 @4; PyPI:numpy  @9; "
	                 "PyPI:pytest ==8.2.0 @10; ",
	                 listing(deps::read_dependencies("requirements-dev.txt", requirements)), "requirements");
	should::is_equal("PyPI:httpx >=0.27 @3; PyPI:rich  @4; PyPI:black ==24.4.0 @8; PyPI:click ^8.1 @12; ",
	                 listing(deps::read_dependencies("pyproject.toml", pyproject)), "pyproject.toml");
}

static void should_read_vcpkg_cmake_and_dd_dependencies()
{
	// clang-format off
	constexpr std::string_view vcpkg =
		"{\n"
		"  \"name\": \"app\",\n"
		"  \"dependencies\": [\n"
		"    \"fmt\",\n"
		"    { \"name\": \"spdlog\", \"version>=\": \"1.13.0\" }\n"
		"  ]\n"
		"}\n";
	constexpr std::string_view cmake =
		"include(FetchContent)\n"
		"# FetchContent_Declare(commented GIT_REPOSITORY x)\n"
		"find_package(Threads REQUIRED)\n"
		"FetchContent_Declare(\n"
		"  json\n"
		"  GIT_REPOSITORY https://github.com/nlohmann/json.git\n"          // 5
		"  GIT_TAG v3.11.3\n"
		")\n"
		"externalproject_add(zlib URL https://zlib.net/zlib.tar.gz)\n";
	constexpr std::string_view dd =
		"{\n"
		"  \"schema\": 1,\n"
		"  \"dependencies\": {\n"
		"    \"libdesktop\": {\n"
		"      \"url\": \"https://github.com/ZacWalk/libdesktop.git\",\n"
		"      \"commit\": \"ee2cd39\"\n"                                  // 5
		"    }\n"
		"  }\n"
		"}\n";
	// clang-format on
	should::is_equal("vcpkg:fmt  @3; vcpkg:spdlog 1.13.0 @4; ", listing(deps::read_dependencies("vcpkg.json", vcpkg)),
	                 "vcpkg.json");
	should::is_equal("CMake:json v3.11.3 @4; CMake:zlib  @8; ",
	                 listing(deps::read_dependencies("CMakeLists.txt", cmake)), "CMakeLists.txt");
	should::is_equal("dd:libdesktop ee2cd39 @3; ", listing(deps::read_dependencies("cmake/dd-dependencies.json", dd)),
	                 "dd-dependencies.json");
	should::is_equal_true(deps::is_dependency_manifest("requirements-dev.txt") &&
	                          deps::is_dependency_manifest("cmake/deps.cmake") &&
	                          !deps::is_dependency_manifest("README.md"),
	                      "which files are read");
}

static void should_find_only_the_dependencies_a_change_adds()
{
	should::is_equal("crates.io:rand 0.8 @2; ",
	                 listing(deps::added_dependencies("Cargo.toml", "[dependencies]\nserde = \"1.0\"\n",
	                                                  "[dependencies]\nserde = \"1.0.200\"\nrand = \"0.8\"\n")),
	                 "a new version is not a new dependency");
	should::is_equal("PyPI:flask  @2; ",
	                 listing(deps::added_dependencies("requirements.txt", "Requests==2.0\nzope_interface\n",
	                                                  "requests==2.1\nZope.Interface>=5\nflask\n")),
	                 "PyPI folds case and separators");
	should::is_equal("NuGet:Serilog 1.0 @1; ",
	                 listing(deps::added_dependencies(
						 "App.csproj", "<PackageReference Include=\"Newtonsoft.Json\" Version=\"13.0.1\" />\n",
						 "<PackageReference Include=\"newtonsoft.json\" Version=\"13.0.3\" />\n"
						 "<PackageReference Include=\"Serilog\" Version=\"1.0\" />\n")),
	                 "NuGet folds case");
}

static void should_name_each_registry_url()
{
	should::is_equal("https://crates.io/api/v1/crates/serde", deps::registry_url(deps::ecosystem::crates, "serde"));
	should::is_equal("https://registry.npmjs.org/@types%2Fnode",
	                 deps::registry_url(deps::ecosystem::npm, "@types/node"), "a scoped npm name escapes its slash");
	should::is_equal("https://pypi.org/pypi/requests/json", deps::registry_url(deps::ecosystem::pypi, "requests"));
	should::is_equal("https://api.nuget.org/v3-flatcontainer/newtonsoft.json/index.json",
	                 deps::registry_url(deps::ecosystem::nuget, "Newtonsoft.Json"), "NuGet's names are lower case");
	should::is_equal("", deps::registry_url(deps::ecosystem::crates, "../admin"), "no name reaches another path");
	should::is_equal("", deps::registry_url(deps::ecosystem::npm, "a b?x"), "no name adds a query");
	should::is_equal("", deps::registry_url(deps::ecosystem::vcpkg, "fmt"), "vcpkg has no registry to ask");
	should::is_equal(false, deps::can_check_online(deps::ecosystem::cmake), "CMake content is not checked");
}

static void should_read_what_each_registry_answers()
{
	// Days from the Unix epoch's seconds, which the conversion to days since 1601 is checked against
	should::is_equal(size_t{code::unix_to_day(1418256000)}, size_t{deps::iso_day("2014-12-11T19:04:38.040Z")},
	                 "an ISO date's day");
	should::is_equal(size_t{0}, size_t{deps::iso_day("2014-13-01")}, "no thirteenth month");
	should::is_equal(size_t{0}, size_t{deps::iso_day("yesterday")}, "no date");

	const auto crate = deps::parse_registry_response(
		deps::ecosystem::crates, 200,
		R"({"crate":{"id":"serde","name":"serde","created_at":"2014-12-05T20:20:39.487502+00:00","downloads":512345678}})");
	should::is_equal_true(crate.checked && crate.exists, "crates.io knows serde");
	should::is_equal(size_t{code::unix_to_day(1417737600)}, size_t{crate.created_day}, "crate created");
	should::is_equal_true(crate.downloads == 512345678, "crate downloads");

	const auto npm = deps::parse_registry_response(
		deps::ecosystem::npm, 200,
		R"({"name":"left-pad","time":{"created":"2014-03-14T01:18:58.209Z","1.0.0":"2014-03-14T01:18:58.209Z"},"versions":{"1.0.0":{}}})");
	should::is_equal_true(npm.checked && npm.exists && npm.downloads == -1, "npm knows left-pad, not its downloads");
	should::is_equal(size_t{code::unix_to_day(1394755200)}, size_t{npm.created_day}, "package created");

	const auto gone = deps::parse_registry_response(
		deps::ecosystem::npm, 200, R"({"name":"gone","time":{"created":"2020-01-01T00:00:00Z","unpublished":{}}})");
	should::is_equal_true(gone.checked && !gone.exists, "an unpublished package is not there to install");

	const auto pypi = deps::parse_registry_response(
		deps::ecosystem::pypi, 200,
		R"({"info":{"name":"x"},"releases":{"0.2":[{"upload_time":"2011-07-10T22:01:44"}],)"
		R"("0.1":[{"upload_time":"2010-02-08T00:00:00"},{"upload_time":"2010-02-07T03:11:00"}],"0.0":[]}})");
	should::is_equal_true(pypi.checked && pypi.exists, "PyPI knows the project");
	should::is_equal(size_t{code::unix_to_day(1265500800)}, size_t{pypi.created_day}, "its first upload");

	const auto nuget = deps::parse_registry_response(deps::ecosystem::nuget, 200, R"({"versions":["1.0.0","13.0.3"]})");
	should::is_equal_true(nuget.checked && nuget.exists && nuget.created_day == 0, "NuGet knows the package");

	const auto missing = deps::parse_registry_response(deps::ecosystem::crates, 404,
	                                                   R"({"errors":[{"detail":"Not Found"}]})");
	should::is_equal_true(missing.checked && !missing.exists && missing.error.empty(),
	                      "404 is an answer: no such name");

	const auto failed = deps::parse_registry_response(deps::ecosystem::pypi, 500, "Internal Server Error");
	should::is_equal_true(!failed.checked && !failed.exists, "500 is no answer");
	should::is_equal("HTTP 500", failed.error, "why it could not be checked");
	should::is_equal_true(!deps::parse_registry_response(deps::ecosystem::npm, 0, {}).error.empty(),
	                      "a failed transfer says so");
}

static void should_flag_a_package_that_is_new_or_little_used()
{
	constexpr uint32_t today = 160000;
	deps::verdict v;
	should::is_equal(false, v.very_new(today), "an unknown age is not new");
	v.created_day = today - 3;
	should::is_equal(true, v.very_new(today), "three days old");
	v.created_day = today - 45;
	should::is_equal(false, v.very_new(today), "six weeks old");
	v.created_day = today + 1;
	should::is_equal(false, v.very_new(today), "a clock ahead of ours");

	should::is_equal(false, v.little_used(), "unknown downloads");
	v.downloads = 999;
	should::is_equal(true, v.little_used(), "under a thousand downloads");
	v.downloads = 1000;
	should::is_equal(false, v.little_used(), "a thousand downloads");
}

void register_projects_tests(tests& suite)
{
	// Projects
	suite.register_test("should run a repository through its dd script", should_run_a_repository_through_its_dd_script);
	suite.register_test("should not list a cmake subdirectory as a project",
	                    should_not_list_a_cmake_subdirectory_as_a_project);
	suite.register_test("should build test and run a cmake preset", should_build_test_and_run_a_cmake_preset);
	suite.register_test("should quote what holds a space", should_quote_what_holds_a_space);
	suite.register_test("should read just recipes and make targets", should_read_just_recipes_and_make_targets);
	suite.register_test("should run a cargo binary and build a library", should_run_a_cargo_binary_and_build_a_library);
	suite.register_test("should list a cargo workspace and its binaries",
	                    should_list_a_cargo_workspace_and_its_binaries);
	suite.register_test("should list a dotnet solution its apps and tests",
	                    should_list_a_dotnet_solution_its_apps_and_tests);
	suite.register_test("should run node scripts with the package manager",
	                    should_run_node_scripts_with_the_package_manager);
	suite.register_test("should run a python package as a module", should_run_a_python_package_as_a_module);
	suite.register_test("should order projects by repository and path within the depth limit",
	                    should_order_projects_by_repository_and_path_within_the_depth_limit);
	suite.register_test("should enter the visual studio environment in powershell",
	                    should_enter_the_visual_studio_environment_in_powershell);

	// Dependencies
	suite.register_test("should read cargo dependencies but not local ones",
	                    should_read_cargo_dependencies_but_not_local_ones);
	suite.register_test("should read package json dependencies but not local ones",
	                    should_read_package_json_dependencies_but_not_local_ones);
	suite.register_test("should read nuget references", should_read_nuget_references);
	suite.register_test("should read python requirements and pyproject", should_read_python_requirements_and_pyproject);
	suite.register_test("should read vcpkg cmake and dd dependencies", should_read_vcpkg_cmake_and_dd_dependencies);
	suite.register_test("should find only the dependencies a change adds",
	                    should_find_only_the_dependencies_a_change_adds);
	suite.register_test("should name each registry url", should_name_each_registry_url);
	suite.register_test("should read what each registry answers", should_read_what_each_registry_answers);
	suite.register_test("should flag a package that is new or little used",
	                    should_flag_a_package_that_is_new_or_little_used);
}
