cmake_minimum_required(VERSION 3.31)

project(mitten
    VERSION 0.1.0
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

# ------------------------------------------------------------------------------
# Application
# ------------------------------------------------------------------------------

add_library(mitten_core STATIC
    src/acp_v1.cpp
    src/acp_v1_turn.cpp
    src/acp_v1_updates.cpp
    src/acp_v2.cpp
    src/agent_config.cpp
    src/elicitation.cpp
    src/json_rpc.cpp
    src/keybindings.cpp
    src/line_diff.cpp
    src/prompt_attachment.cpp
    src/prompt_editor.cpp
    src/prompt_snippet.cpp
    src/stdio_transport.cpp
    src/vi_prompt.cpp
)

target_include_directories(mitten_core PUBLIC ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(mitten_core PUBLIC glaze::glaze Threads::Threads)
target_compile_definitions(mitten_core PRIVATE MITTEN_VERSION="${PROJECT_VERSION}")

add_executable(${PROJECT_NAME}
    src/main.cpp
    src/tui.cpp
    src/tui_auth.cpp
    src/tui_commands.cpp
    src/tui_form.cpp
    src/tui_input.cpp
    src/tui_render.cpp
    src/tui_transcript.cpp
)

target_link_libraries(${PROJECT_NAME}
    PRIVATE
        mitten_core
        ftxui::component
        cli20::cli20
)

foreach(target IN ITEMS mitten_core ${PROJECT_NAME})
    target_compile_options(${target} PRIVATE $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-Wall;-Wextra;-Wpedantic>)
endforeach()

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
