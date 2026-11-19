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
    GIT_TAG main
    GIT_SHALLOW TRUE
    EXCLUDE_FROM_ALL
)

FetchContent_MakeAvailable(ftxui glaze cli20)

# ------------------------------------------------------------------------------
# Application
# ------------------------------------------------------------------------------

add_executable(${PROJECT_NAME}
    src/main.cpp
)

target_include_directories(${PROJECT_NAME}
    PRIVATE
        ${PROJECT_SOURCE_DIR}/include
)

target_link_libraries(${PROJECT_NAME}
    PRIVATE
        ftxui::screen
        ftxui::dom
        ftxui::component
        glaze::glaze
        cli20::cli20
        Threads::Threads
)

target_compile_options(${PROJECT_NAME}
    PRIVATE
        $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:
            -Wall
            -Wextra
            -Wpedantic
        >
)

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
