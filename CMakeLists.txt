cmake_minimum_required(VERSION 3.21)

project(dde LANGUAGES CXX VERSION 1.0.0)

# libdesktop has a Windows backend, built with MSVC against the Windows SDK, and a Linux one.
if(WIN32 AND NOT MSVC)
    message(FATAL_ERROR "On Windows dde builds with MSVC and the Windows SDK.")
elseif(NOT WIN32 AND NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
    message(FATAL_ERROR "dde builds on Windows and Linux, the systems libdesktop has backends for.")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(MSVC)
    # Statically linked CRT, so the executable runs with no redistributable. Set
    # before the platform layer is pulled in, so it is built the same way.
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

    set(CMAKE_CXX_FLAGS_DEBUG "/Od /Zi /RTC1 /D_DEBUG")
    set(CMAKE_CXX_FLAGS_RELEASE "/Ox /Oi /Ot /Oy /GF /Gy /Zi /DNDEBUG")
else()
    # Debug checks what MSVC's debug library checks, an index past the end among them, in libdesktop too.
    add_compile_definitions($<$<CONFIG:Debug>:_GLIBCXX_ASSERTIONS>)
endif()

# libdesktop's pin is in cmake/dd-dependencies.json. A sibling ../libdesktop checkout is built in its place when there
# is one, so a local edit there reaches this build at once; CI and a fresh clone build the pin.
option(DD_SIBLINGS "Build a dependency from the sibling checkout its declaration names, where one exists" ON)
include(FetchContent)
include("${CMAKE_CURRENT_SOURCE_DIR}/.dd/dependencies.cmake")
dd_load_dependencies("${CMAKE_CURRENT_SOURCE_DIR}/cmake/dd-dependencies.json")

libdesktop_add_app(dde
    SOURCES
        src/app.cpp
        src/app_bars.cpp
        src/app_changes.cpp
        src/app_disk.cpp
        src/app_commands.cpp
        src/app_views.cpp
        src/commands.cpp
        src/cpp_index.cpp
        src/cpp_lex.cpp
        src/dd_project.cpp
        src/diff.cpp
        src/document.cpp
        src/document_syntax.cpp
        src/json.cpp
        src/quick_open.cpp
        src/tests.cpp
        src/tests_cpp.cpp
        src/tool_output.cpp
        src/tool_runner.cpp
        src/util.cpp
        src/view_diff.cpp
        src/workspace.cpp
    ICON        src/res/app.ico
    DESCRIPTION "dd edit"
    OUTPUT_NAME dde-64
    EMBED       src/res/icons.ttf
)

target_include_directories(dde PRIVATE src)
target_link_libraries(dde PRIVATE libdesktop::ui)

if(MSVC)
    target_compile_options(dde PRIVATE /W4 /MP)

    target_link_options(dde PRIVATE
        /DEBUG
        $<$<CONFIG:Release>:/OPT:REF>
        $<$<CONFIG:Release>:/OPT:ICF>
    )
else()
    target_compile_options(dde PRIVATE -Wall -Wextra)
endif()

set_target_properties(dde PROPERTIES
    DEBUG_POSTFIX d
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_SOURCE_DIR}/exe"
    RUNTIME_OUTPUT_DIRECTORY_DEBUG "${CMAKE_SOURCE_DIR}/exe"
    RUNTIME_OUTPUT_DIRECTORY_RELEASE "${CMAKE_SOURCE_DIR}/exe"
)

target_precompile_headers(dde PRIVATE src/pch.h)

include(CTest)
if(BUILD_TESTING)
    add_test(NAME dde.unit COMMAND dde /test)
    set_tests_properties(dde.unit PROPERTIES
        LABELS "dde;unit;headless"
        WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
        TIMEOUT 120
    )
    # An agent's session, as libdesktop's agent mode serves one: the window out of sight on a small folder, its
    # controls, its commands and a screenshot
    libdesktop_add_agent_test(dde ARGS "${CMAKE_SOURCE_DIR}/docs" LABELS dde headless)
endif()
