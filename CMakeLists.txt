cmake_minimum_required(VERSION 3.31)

project(mitten
    VERSION 1.0.0
    DESCRIPTION "Terminal Frontend for Agents"
    LANGUAGES CXX
)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

include(FetchContent)
include(CTest)
include(GNUInstallDirs)

find_package(Threads REQUIRED)
find_package(Git QUIET)

# ------------------------------------------------------------------------------
# FTXUI
# ------------------------------------------------------------------------------

set(FTXUI_BUILD_EXAMPLES OFF)
set(FTXUI_BUILD_DOCS OFF)
set(FTXUI_BUILD_TESTS OFF)
set(FTXUI_ENABLE_INSTALL OFF)

FetchContent_Declare(
    ftxui
    GIT_REPOSITORY https://github.com/ArthurSonzogni/FTXUI.git
    GIT_TAG v7.0.3
    GIT_SHALLOW TRUE
    EXCLUDE_FROM_ALL
)

# ------------------------------------------------------------------------------
# Glaze
# ------------------------------------------------------------------------------

FetchContent_Declare(
    glaze
    GIT_REPOSITORY https://github.com/stephenberry/glaze.git
    GIT_TAG v8.4.0
    GIT_SHALLOW TRUE
    EXCLUDE_FROM_ALL
)

# ------------------------------------------------------------------------------
# CLI20
# ------------------------------------------------------------------------------

set(CXX_CLI20_ENABLE_TEST OFF)
set(CXX_CLI20_ENABLE_MODULE OFF)

FetchContent_Declare(
    cli20
    GIT_REPOSITORY https://github.com/CLI20-dev/cli20.git
    GIT_TAG 85c9cddf69b63978943420316a324d4deebbafa9
    EXCLUDE_FROM_ALL
)

FetchContent_MakeAvailable(ftxui glaze cli20)
include(cmake/FtxuiSynchronizedOutput.cmake)
include(cmake/FtxuiDistinctReturn.cmake)

# ------------------------------------------------------------------------------
# Application
# ------------------------------------------------------------------------------

add_subdirectory(libs/queues)

add_library(mitten_core STATIC
    src/acp_session.cpp
    src/acp_session_config.cpp
    src/acp_turn.cpp
    src/acp_updates.cpp
    src/acp_v1.cpp
    src/acp_v2.cpp
    src/acp_v2_tools.cpp
    src/activity_tracker.cpp
    src/agent_config.cpp
    src/agent_connection.cpp
    src/clipboard.cpp
    src/elicitation.cpp
    src/event_trace.cpp
    src/http_url.cpp
    src/interactive_command.cpp
    src/json_rpc.cpp
    src/keybindings.cpp
    src/line_diff.cpp
    src/link_openers.cpp
    src/markdown_link.cpp
    src/prompt_archive.cpp
    src/prompt_attachment.cpp
    src/prompt_editor.cpp
    src/prompt_file.cpp
    src/prompt_history.cpp
    src/prompt_snippet.cpp
    src/session_manager.cpp
    src/session_manager_executor.cpp
    src/session_manager_lifecycle.cpp
    src/session_manager_publication.cpp
    src/session_manager_routing.cpp
    src/scheduled_prompt.cpp
    src/session_publication_store.cpp
    src/stdio_transport.cpp
    src/terminal_text_filter.cpp
    src/transcript_content.cpp
    src/working_directory.cpp
    src/workspace_file_search.cpp
)

target_include_directories(mitten_core PUBLIC ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(mitten_core PUBLIC mitten::queues Threads::Threads PRIVATE glaze::glaze)
target_compile_definitions(mitten_core PRIVATE MITTEN_VERSION="${PROJECT_VERSION}")

# TUI rendering support shared by the application, the TUI tests and the opt-in transcript benchmark, so that each
# source compiles once per configuration. It needs only the FTXUI DOM; tui_tool_details.cpp reads an FTXUI private
# header and parses JSON, so those dependencies stay private.
add_library(mitten_tui_support STATIC
    src/tui_markdown.cpp
    src/tui_quota.cpp
    src/tui_rows.cpp
    src/tui_style.cpp
    src/tui_tool_details.cpp
    src/tui_transcript.cpp
    src/tui_transcript_layout.cpp
    src/vi_prompt.cpp
)
target_include_directories(mitten_tui_support SYSTEM PRIVATE "${ftxui_SOURCE_DIR}/src")
target_link_libraries(mitten_tui_support PUBLIC mitten_core ftxui::dom PRIVATE glaze::glaze)

# Form editing needs FTXUI components and has no dependency on the Tui application state, so the TUI tests can
# exercise it directly.
add_library(mitten_tui_form STATIC
    src/tui_form_editor.cpp
)
target_link_libraries(mitten_tui_form PUBLIC mitten_tui_support ftxui::component)

# The interactive application without command-line parsing, shared by the executable and the in-process TUI tests.
add_library(mitten_tui_app STATIC
    src/tui.cpp
    src/tui_catalog.cpp
    src/tui_auth.cpp
    src/tui_commands.cpp
    src/tui_debug.cpp
    src/tui_information.cpp
    src/tui_form.cpp
    src/tui_input.cpp
    src/tui_links.cpp
    src/tui_prompt.cpp
    src/tui_render.cpp
    src/tui_schedule.cpp
    src/tui_sessions.cpp
    src/tui_vi.cpp
)

set(MITTEN_COMPILER_NAME "${CMAKE_CXX_COMPILER_ID}")
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
    set(MITTEN_COMPILER_NAME "GCC")
elseif(CMAKE_CXX_COMPILER_ID STREQUAL "AppleClang")
    set(MITTEN_COMPILER_NAME "Apple Clang")
endif()

set(MITTEN_BUILD_INFO_SOURCE "${PROJECT_BINARY_DIR}/generated/$<CONFIG>/build_info.cpp")
add_custom_target(mitten_build_info
    COMMAND "${CMAKE_COMMAND}"
        "-DMITTEN_SOURCE_DIR=${PROJECT_SOURCE_DIR}"
        "-DMITTEN_BUILD_INFO_SOURCE=${MITTEN_BUILD_INFO_SOURCE}"
        "-DMITTEN_VERSION=${PROJECT_VERSION}"
        "-DMITTEN_BUILD_TYPE=$<CONFIG>"
        "-DMITTEN_COMPILER_NAME=${MITTEN_COMPILER_NAME}"
        "-DMITTEN_COMPILER_VERSION=${CMAKE_CXX_COMPILER_VERSION}"
        "-DGIT_EXECUTABLE=${GIT_EXECUTABLE}"
        -P "${PROJECT_SOURCE_DIR}/cmake/GenerateBuildInfo.cmake"
    BYPRODUCTS "${MITTEN_BUILD_INFO_SOURCE}"
    COMMENT "Generate mitten build information"
    VERBATIM
)
target_sources(mitten_tui_app PRIVATE "${MITTEN_BUILD_INFO_SOURCE}")
target_include_directories(mitten_tui_app SYSTEM PRIVATE "${ftxui_SOURCE_DIR}/src")
add_dependencies(mitten_tui_app mitten_build_info)
target_link_libraries(mitten_tui_app PUBLIC mitten_tui_form PRIVATE glaze::glaze)

add_executable(${PROJECT_NAME} src/main.cpp)

target_link_libraries(${PROJECT_NAME}
    PRIVATE
        mitten_tui_app
        cli20::cli20
)

foreach(target IN ITEMS mitten_core mitten_tui_support mitten_tui_form mitten_tui_app ${PROJECT_NAME})
    target_compile_options(${target} PRIVATE $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-Wall;-Wextra;-Wpedantic>)
endforeach()

add_subdirectory(benchmarks EXCLUDE_FROM_ALL)

# ------------------------------------------------------------------------------
# Tests
# ------------------------------------------------------------------------------

if(BUILD_TESTING)
    set(INSTALL_GTEST OFF)

    FetchContent_Declare(
        googletest
        GIT_REPOSITORY https://github.com/google/googletest.git
        GIT_TAG v1.18.0
        GIT_SHALLOW TRUE
        EXCLUDE_FROM_ALL
    )

    FetchContent_MakeAvailable(googletest)

    include(GoogleTest)

    if(EXISTS "${PROJECT_SOURCE_DIR}/tests/CMakeLists.txt")
        add_subdirectory(tests)
    endif()
endif()

# ------------------------------------------------------------------------------
# Installation
# ------------------------------------------------------------------------------

install(
    TARGETS ${PROJECT_NAME}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)
