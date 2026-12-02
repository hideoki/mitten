include("${CMAKE_CURRENT_LIST_DIR}/BuildVersion.cmake")
mitten_display_version("${MITTEN_VERSION}" "${MITTEN_SOURCE_DIR}" "${GIT_EXECUTABLE}" MITTEN_DISPLAY_VERSION)

set(MITTEN_GIT_BRANCH "unknown")
set(MITTEN_GIT_COMMIT "unknown")

if(GIT_EXECUTABLE AND EXISTS "${MITTEN_SOURCE_DIR}/.git")
    execute_process(
        COMMAND "${GIT_EXECUTABLE}" symbolic-ref --quiet --short HEAD
        WORKING_DIRECTORY "${MITTEN_SOURCE_DIR}"
        OUTPUT_VARIABLE branch
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_QUIET
    )
    execute_process(
        COMMAND "${GIT_EXECUTABLE}" describe --always --dirty --abbrev=12 "--exclude=*"
        WORKING_DIRECTORY "${MITTEN_SOURCE_DIR}"
        OUTPUT_VARIABLE commit
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_QUIET
    )
    if(NOT "${branch}" STREQUAL "")
        set(MITTEN_GIT_BRANCH "${branch}")
    elseif(NOT "${commit}" STREQUAL "")
        set(MITTEN_GIT_BRANCH "detached HEAD")
    endif()
    if(NOT "${commit}" STREQUAL "")
        set(MITTEN_GIT_COMMIT "${commit}")
    endif()
endif()

if(MITTEN_BUILD_TYPE STREQUAL "")
    set(MITTEN_BUILD_TYPE "Default")
endif()
string(TIMESTAMP MITTEN_BUILD_TIME "%Y-%m-%dT%H:%M:%SZ" UTC)

foreach(field IN ITEMS MITTEN_DISPLAY_VERSION MITTEN_GIT_BRANCH MITTEN_BUILD_TYPE)
    string(REPLACE "\\" "\\\\" ${field} "${${field}}")
    string(REPLACE "\"" "\\\"" ${field} "${${field}}")
endforeach()

configure_file("${MITTEN_SOURCE_DIR}/src/build_info.cpp.in" "${MITTEN_BUILD_INFO_SOURCE}" @ONLY)
