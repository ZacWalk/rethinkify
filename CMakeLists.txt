cmake_minimum_required(VERSION 3.21)

project(rethinkify LANGUAGES CXX VERSION 1.1.0)

# libdesktop has a Windows backend, built with MSVC against the Windows SDK, and a Linux one.
if(WIN32 AND NOT MSVC)
    message(FATAL_ERROR "On Windows rethinkify builds with MSVC and the Windows SDK.")
elseif(NOT WIN32 AND NOT CMAKE_SYSTEM_NAME STREQUAL "Linux" AND NOT APPLE)
    message(FATAL_ERROR "rethinkify builds on Windows, Linux, and macOS.")
endif()

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(MSVC)
    # Statically linked CRT, so the executable runs with no redistributable. Set
    # before the platform layer is pulled in, so it is built the same way.
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

    set(CMAKE_CXX_FLAGS_DEBUG "/Od /Zi /RTC1 /D_DEBUG")
    set(CMAKE_CXX_FLAGS_RELEASE "/O2 /Ob2 /Oi /Ot /Oy /GF /Gy /Zi /DNDEBUG")
    foreach(_lang IN ITEMS C CXX)
        if(DEFINED CMAKE_${_lang}_FLAGS_RELWITHDEBINFO)
            string(REGEX REPLACE "(^| )/Ob1( |$)" "\\1/Ob2\\2"
                CMAKE_${_lang}_FLAGS_RELWITHDEBINFO "${CMAKE_${_lang}_FLAGS_RELWITHDEBINFO}")
        endif()
    endforeach()
else()
    # Debug checks what MSVC's debug library checks, an index past the end among them, in libdesktop too.
    add_compile_definitions($<$<CONFIG:Debug>:_GLIBCXX_ASSERTIONS>)
endif()

# libdesktop's pin is in cmake/dd-dependencies.json. A sibling ../libdesktop checkout is built in its place when there
# is one, so a local edit there reaches this build at once; CI and a fresh clone build the pin.
option(DD_SIBLINGS "Build a dependency from the sibling checkout its declaration names, where one exists" ON)
include(FetchContent)
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/dependencies.cmake")
dd_load_dependencies("${CMAKE_CURRENT_SOURCE_DIR}/cmake/dd-dependencies.json")

libdesktop_add_app(rethinkify
    SOURCES
        src/app.cpp
        src/app_bars.cpp
        src/app_changes.cpp
        src/app_commands.cpp
        src/app_disk.cpp
        src/app_explore.cpp
        src/app_mcp.cpp
        src/app_projects.cpp
        src/app_review.cpp
        src/app_updates.cpp
        src/app_views.cpp
        src/cmake_project.cpp
        src/code_model.cpp
        src/commands.cpp
        src/cpp_index.cpp
        src/cpp_lex.cpp
        src/cpp_refs.cpp
        src/cpp_resolve.cpp
        src/deps.cpp
        src/diff.cpp
        src/document.cpp
        src/document_syntax.cpp
        src/explore_model.cpp
        src/git_history.cpp
        src/json.cpp
        src/lang_parsers.cpp
        src/projects.cpp
        src/quick_open.cpp
        src/reverse_index.cpp
        src/review_audit.cpp
        src/review_model.cpp
        src/review_signals.cpp
        src/sidebar_charts.cpp
        src/tests.cpp
        src/tests_cpp.cpp
        src/tests_projects.cpp
        src/tests_review_signals.cpp
        src/tests_trends.cpp
        src/trends.cpp
        src/util.cpp
        src/view_diff.cpp
        src/view_explore.cpp
        src/workspace.cpp
    ICON        src/res/app.ico
    DESCRIPTION "Rethinkify"
    VERSION     "${PROJECT_VERSION}"
    OUTPUT_NAME rethinkify-64
    EMBED       src/res/icons.ttf
)

target_include_directories(rethinkify PRIVATE src)
target_compile_definitions(rethinkify PRIVATE RETHINKIFY_VERSION="${PROJECT_VERSION}")
target_link_libraries(rethinkify PRIVATE libdesktop::ui)

if(MSVC)
    target_compile_options(rethinkify PRIVATE /W4 /MP /EHsc)

    target_link_options(rethinkify PRIVATE
        /DEBUG
        $<$<CONFIG:Release>:/OPT:REF>
        $<$<CONFIG:Release>:/OPT:ICF>
    )
else()
    target_compile_options(rethinkify PRIVATE -Wall -Wextra)
endif()

set_target_properties(rethinkify PROPERTIES
    DEBUG_POSTFIX d
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_SOURCE_DIR}/exe"
    RUNTIME_OUTPUT_DIRECTORY_DEBUG "${CMAKE_SOURCE_DIR}/exe"
    RUNTIME_OUTPUT_DIRECTORY_RELEASE "${CMAKE_SOURCE_DIR}/exe"
)

target_precompile_headers(rethinkify PRIVATE src/pch.h)

if(WIN32 OR CMAKE_SYSTEM_NAME STREQUAL "Linux")
    include(cmake/Packaging.cmake)
endif()

include(CTest)
if(BUILD_TESTING)
    add_test(NAME rethinkify.unit COMMAND rethinkify /test)
    set_tests_properties(rethinkify.unit PROPERTIES
        LABELS "rethinkify;unit;headless"
        WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
        TIMEOUT 120
    )
    # An agent's session, as libdesktop's agent mode serves one: the window out of sight on a small folder, its
    # controls, its commands and a screenshot
    libdesktop_add_agent_test(rethinkify ARGS "${CMAKE_SOURCE_DIR}/docs" LABELS rethinkify headless)
    find_package(Python3 3.9 QUIET COMPONENTS Interpreter)
    if(Python3_Interpreter_FOUND)
        add_test(NAME rethinkify-mcp
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/tools/test_mcp_session.py"
                    "${libdesktop_SOURCE_DIR}/tools" "$<TARGET_FILE:rethinkify>")
        set_tests_properties(rethinkify-mcp PROPERTIES LABELS "rethinkify;headless" TIMEOUT 120)
        if(NOT WIN32)
            set_tests_properties(rethinkify-mcp PROPERTIES ENVIRONMENT "SDL_VIDEODRIVER=offscreen")
        endif()
    endif()
endif()
