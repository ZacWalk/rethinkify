cmake_minimum_required(VERSION 3.21)

project(rethinkify LANGUAGES C VERSION 1.2.0)

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# libdesktop has a Windows backend, built with MSVC against the Windows SDK, a Linux one, and a macOS one.
if(WIN32 AND NOT MSVC)
    message(FATAL_ERROR "On Windows rethinkify builds with MSVC and the Windows SDK.")
elseif(NOT WIN32 AND NOT CMAKE_SYSTEM_NAME STREQUAL "Linux" AND NOT APPLE)
    message(FATAL_ERROR "rethinkify builds on Windows, Linux, and macOS.")
endif()

option(DD_SANITIZE "Instrument the application, tests and dependencies with AddressSanitizer" OFF)
if(DD_SANITIZE)
    if(MSVC)
        string(REGEX REPLACE "/RTC[1csu]+" "" CMAKE_C_FLAGS_DEBUG "${CMAKE_C_FLAGS_DEBUG}")
        add_compile_options(/fsanitize=address)
        add_link_options(/INCREMENTAL:NO)
    elseif(CMAKE_C_COMPILER_ID STREQUAL "GNU")
        add_compile_options(-fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer)
        add_link_options(-fsanitize=address,undefined)
    else()
        add_compile_options(-fsanitize=address -fno-omit-frame-pointer)
        add_link_options(-fsanitize=address)
    endif()
endif()

if(MSVC)
    # Statically linked CRT, so the executable runs with no redistributable. Set
    # before the platform layer is pulled in, so it is built the same way.
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

    if(NOT DD_SANITIZE)
        set(CMAKE_C_FLAGS_DEBUG "/Od /Zi /RTC1 /D_DEBUG")
    else()
        set(CMAKE_C_FLAGS_DEBUG "/Od /Zi /D_DEBUG")
    endif()
    set(CMAKE_C_FLAGS_RELEASE "/O2 /Ob2 /Oi /Ot /Oy /GF /Gy /Zi /DNDEBUG")
    if(DEFINED CMAKE_C_FLAGS_RELWITHDEBINFO)
        string(REGEX REPLACE "(^| )/Ob1( |$)" "\\1/Ob2\\2"
            CMAKE_C_FLAGS_RELWITHDEBINFO "${CMAKE_C_FLAGS_RELWITHDEBINFO}")
    endif()
endif()

include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/dd-c.cmake")

# libdesktop's pin is in cmake/dd-dependencies.json. A sibling ../libdesktop checkout is built in its place when there
# is one, so a local edit there reaches this build at once; CI and a fresh clone build the pin.
option(DD_SIBLINGS "Build a dependency from the sibling checkout its declaration names, where one exists" ON)
include(FetchContent)
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/dependencies.cmake")
dd_load_dependencies("${CMAKE_CURRENT_SOURCE_DIR}/cmake/dd-dependencies.json")

set(RT_SRC "${CMAKE_CURRENT_SOURCE_DIR}/src")

set(rethinkify_common_sources
    src/rt_address.c
    src/rt_alloc.c
    src/rt_app.c
    src/rt_audit.c
    src/rt_calc.c
    src/rt_changes.c
    src/rt_chrome.c
    src/rt_cli.c
    src/rt_cmake.c
    src/rt_cmd.c
    src/rt_code.c
    src/rt_cparse.c
    src/rt_csv.c
    src/rt_deps.c
    src/rt_diff.c
    src/rt_diffview.c
    src/rt_disk.c
    src/rt_doc.c
    src/rt_docview.c
    src/rt_edit.c
    src/rt_explore.c
    src/rt_explore_model.c
    src/rt_explore_view.c
    src/rt_explore_wire.c
    src/rt_find.c
    src/rt_flow.c
    src/rt_git.c
    src/rt_history.c
    src/rt_gitignore.c
    src/rt_index.c
    src/rt_index_build.c
    src/rt_index_query.c
    src/rt_job.c
    src/rt_lang.c
    src/rt_lex.c
    src/rt_main.c
    src/rt_mcp.c
    src/rt_menu.c
    src/rt_palette.c
    src/rt_path.c
    src/rt_proc.c
    src/rt_projects.c
    src/rt_queue.c
    src/rt_quick.c
    src/rt_refs.c
    src/rt_resolve.c
    src/rt_resolve_nav.c
    src/rt_resolve_query.c
    src/rt_review.c
    src/rt_review_model.c
    src/rt_reviewinputs.c
    src/rt_rindex.c
    src/rt_seams.c
    src/rt_search.c
    src/rt_searchview.c
    src/rt_settings.c
    src/rt_sidebar.c
    src/rt_sig_checks.c
    src/rt_sig_clone.c
    src/rt_sig_scan.c
    src/rt_signals.c
    src/rt_sort.c
    src/rt_sys.c
    src/rt_tree.c
    src/rt_trends.c
    src/rt_ui_window.c
    src/rt_updates.c
    src/rt_util.c
    src/rt_workspace.c
)

libdesktop_add_app(rethinkify
    SOURCES     src/main.c ${rethinkify_common_sources}
    ICON        src/res/app.ico
    DESCRIPTION "Rethinkify"
    VERSION     "${PROJECT_VERSION}"
    OUTPUT_NAME rethinkify-64
    EMBED       src/res/icons.ttf
)
dd_c_target(rethinkify)
target_include_directories(rethinkify PRIVATE "${RT_SRC}" include)
target_compile_definitions(rethinkify PRIVATE RETHINKIFY_VERSION="${PROJECT_VERSION}" RETHINKIFY_CONFIG="$<CONFIG>")
target_link_libraries(rethinkify PRIVATE libdesktop::ui libdesktop::web)

if(MSVC)
    target_compile_options(rethinkify PRIVATE /MP)
    target_link_options(rethinkify PRIVATE
        /DEBUG
        $<$<CONFIG:Release>:/OPT:REF>
        $<$<CONFIG:Release>:/OPT:ICF>
    )
endif()

set_target_properties(rethinkify PROPERTIES
    DEBUG_POSTFIX d
    RUNTIME_OUTPUT_DIRECTORY "${PROJECT_SOURCE_DIR}/exe"
    RUNTIME_OUTPUT_DIRECTORY_DEBUG "${PROJECT_SOURCE_DIR}/exe"
    RUNTIME_OUTPUT_DIRECTORY_RELEASE "${PROJECT_SOURCE_DIR}/exe"
)
if(DD_SANITIZE)
    set_target_properties(rethinkify PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/exe"
        RUNTIME_OUTPUT_DIRECTORY_DEBUG "${CMAKE_CURRENT_BINARY_DIR}/exe")
endif()

if(WIN32 OR CMAKE_SYSTEM_NAME STREQUAL "Linux")
    include(cmake/Packaging.cmake)
endif()

include(CTest)
if(BUILD_TESTING)
    add_executable(rethinkify_tests
        ${rethinkify_common_sources}
        tests/dd_test.h
        tests/rt_test_support.h
        tests/rt_test_support.c
        tests/rethinkify_tests_main.c
        tests/address_tests.c
        tests/app_tests.c
        tests/audit_tests.c
        tests/calc_tests.c
        tests/changes_tests.c
        tests/chrome_tests.c
        tests/cli_tests.c
        tests/cmake_tests.c
        tests/cmd_tests.c
        tests/code_tests.c
        tests/cparse_tests.c
        tests/deps_tests.c
        tests/diff_tests.c
        tests/disk_tests.c
        tests/doc_tests.c
        tests/docview_tests.c
        tests/edit_tests.c
        tests/explore_tests.c
        tests/find_tests.c
        tests/flow_tests.c
        tests/git_tests.c
        tests/gitignore_tests.c
        tests/history_tests.c
        tests/index_tests.c
        tests/job_tests.c
        tests/lang_tests.c
        tests/lex_tests.c
        tests/main_tests.c
        tests/mcp_tests.c
        tests/menu_tests.c
        tests/path_tests.c
        tests/proc_tests.c
        tests/projects_tests.c
        tests/projview_tests.c
        tests/quick_tests.c
        tests/refs_tests.c
        tests/resolve_tests.c
        tests/review_tests.c
        tests/reviewinputs_tests.c
        tests/rindex_tests.c
        tests/search_tests.c
        tests/searchview_tests.c
        tests/settings_tests.c
        tests/sidebar_tests.c
        tests/signals_tests.c
        tests/tree_tests.c
        tests/trends_tests.c
        tests/updates_tests.c
        tests/util_tests.c
        tests/workspace_tests.c
    )
    dd_c_target(rethinkify_tests)
    target_include_directories(rethinkify_tests PRIVATE "${RT_SRC}" include tests)
    target_compile_definitions(rethinkify_tests PRIVATE RETHINKIFY_VERSION="${PROJECT_VERSION}" RETHINKIFY_CONFIG="$<CONFIG>")
    target_link_libraries(rethinkify_tests PRIVATE libdesktop::platform libdesktop::ui libdesktop::web)
    if(MSVC)
        target_compile_options(rethinkify_tests PRIVATE /MP)
    endif()
    set_target_properties(rethinkify_tests PROPERTIES DEBUG_POSTFIX d)

    set(rethinkify_suites
        address app audit calc changes chrome cli cmake cmd code cparse deps diff disk doc docview
        edit explore find flow git gitignore history index job lang lex main mcp menu path proc projects
        projview quick refs resolve review reviewinputs rindex search searchview settings sidebar
        signals tree trends updates util workspace)
    foreach(suite IN LISTS rethinkify_suites)
        set(test_name "rethinkify-${suite}")
        if(suite STREQUAL "mcp")
            set(test_name "rethinkify-mcp-unit")
        endif()
        add_test(NAME "${test_name}"
            COMMAND rethinkify_tests --data "${PROJECT_SOURCE_DIR}/tests" "${suite}.*")
        set_tests_properties("${test_name}" PROPERTIES
            LABELS "rethinkify;unit;headless"
            WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}"
            TIMEOUT 120)
        if(APPLE)
            set_tests_properties("${test_name}" PROPERTIES
                ENVIRONMENT "SDL_VIDEODRIVER=dummy;SDL_AUDIO_DRIVER=dummy")
        elseif(NOT WIN32)
            set_tests_properties("${test_name}" PROPERTIES
                ENVIRONMENT "SDL_VIDEODRIVER=offscreen;SDL_AUDIO_DRIVER=dummy;DBUS_SESSION_BUS_ADDRESS=disabled:")
        endif()
    endforeach()

    # The vendored dd.h and dd_test.h are dd's own (cmake/dd-h.cmake).
    add_test(NAME dd-h COMMAND "${CMAKE_COMMAND}" "-DROOT=${PROJECT_SOURCE_DIR}"
        -P "${PROJECT_SOURCE_DIR}/cmake/dd-h.cmake")
    set_tests_properties(dd-h PROPERTIES LABELS "rethinkify;unit;headless" TIMEOUT 60)

    # dd's allocation-site test: no source outside tests/dd_test.h calls the C runtime's allocator.
    add_test(NAME alloc-sites COMMAND "${CMAKE_COMMAND}" "-DROOT=${CMAKE_CURRENT_SOURCE_DIR}"
        "-DDIRS=src;include;tests" "-DALLOWED=tests/dd_test.h"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/alloc-sites.cmake")
    set_tests_properties(alloc-sites PROPERTIES LABELS "rethinkify;unit;headless" TIMEOUT 60
        PASS_REGULAR_EXPRESSION "alloc-sites: [1-9][0-9]* C files checked, none allocates outside the base")

    # An agent's session, as libdesktop's agent mode serves one: the window out of sight on a small folder, its
    # controls, its commands and a screenshot.
    libdesktop_add_agent_test(rethinkify ARGS "${PROJECT_SOURCE_DIR}/docs" LABELS rethinkify headless)
    find_package(Python3 3.9 QUIET COMPONENTS Interpreter)
    if(Python3_Interpreter_FOUND)
        add_test(NAME rethinkify-mcp
            COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/tools/test_mcp_session.py"
                    "${libdesktop_SOURCE_DIR}/tools" "$<TARGET_FILE:rethinkify>")
        set_tests_properties(rethinkify-mcp PROPERTIES LABELS "rethinkify;headless" TIMEOUT 120)
        if(APPLE)
            set_tests_properties(rethinkify-mcp PROPERTIES
                ENVIRONMENT "SDL_VIDEODRIVER=dummy;SDL_AUDIO_DRIVER=dummy")
        elseif(NOT WIN32)
            set_tests_properties(rethinkify-mcp PROPERTIES
                ENVIRONMENT "SDL_VIDEODRIVER=offscreen;SDL_AUDIO_DRIVER=dummy;DBUS_SESSION_BUS_ADDRESS=disabled:")
        endif()
    endif()
endif()
