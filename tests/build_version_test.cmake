# Checks mitten_build_version() and the generated source against temporary local Git repositories. Requires -DGIT_EXECUTABLE.
include("${CMAKE_CURRENT_LIST_DIR}/../cmake/BuildVersion.cmake")
set(generator "${CMAKE_CURRENT_LIST_DIR}/../cmake/GenerateBuildInfo.cmake")
set(template "${CMAKE_CURRENT_LIST_DIR}/../src/build_info.cpp.in")

set(root "${MITTEN_TEST_DIRECTORY}")
file(REMOVE_RECURSE "${root}")
file(MAKE_DIRECTORY "${root}")

function(git directory)
    execute_process(
        COMMAND "${GIT_EXECUTABLE}" -c user.name=Test -c user.email=test@example.test -c commit.gpgsign=false
            -c tag.gpgsign=false ${ARGN}
        WORKING_DIRECTORY "${directory}"
        RESULT_VARIABLE status
        OUTPUT_QUIET ERROR_VARIABLE error
    )
    if(NOT status EQUAL 0)
        message(FATAL_ERROR "git ${ARGN} failed: ${error}")
    endif()
endfunction()

# The revision is compared with a regular expression because it contains the abbreviated commit hash.
function(expect directory expected_version expected_revision)
    mitten_build_version("1.0.0" "${directory}" "${GIT_EXECUTABLE}" version revision)
    if(NOT version STREQUAL expected_version OR NOT revision MATCHES "^${expected_revision}$")
        message(FATAL_ERROR "${directory}: expected ${expected_version} / ${expected_revision} but got ${version} / ${revision}")
    endif()
endfunction()

set(HASH "[0-9a-f]+")

set(repo "${root}/repo")
file(MAKE_DIRECTORY "${repo}")
git("${repo}" init -q)
expect("${repo}" "1.0.0-unknown" "unknown")  # No commits yet.

file(WRITE "${repo}/tracked.txt" "one\n")
git("${repo}" add tracked.txt)
git("${repo}" commit -q -m first)
expect("${repo}" "1.0.0-dev" "${HASH}")  # No release tag.
git("${repo}" tag v2.0.0)
git("${repo}" tag v1.0.1)
git("${repo}" tag v0.9.0)
expect("${repo}" "1.0.0-dev" "${HASH}")  # Unrelated and other-version tags do not count.

git("${repo}" tag v1.0.0)
expect("${repo}" "1.0.0" "v1.0.0-0-g${HASH}")
file(WRITE "${repo}/untracked.txt" "x\n")
expect("${repo}" "1.0.0" "v1.0.0-0-g${HASH}")  # Untracked files do not make the build dirty.
file(WRITE "${repo}/tracked.txt" "two\n")
expect("${repo}" "1.0.0-dirty" "v1.0.0-0-g${HASH}-dirty")
git("${repo}" add tracked.txt)
expect("${repo}" "1.0.0-dirty" "v1.0.0-0-g${HASH}-dirty")  # Staged modification.
git("${repo}" commit -q -m second)
expect("${repo}" "1.0.0-dev" "v1.0.0-1-g${HASH}")
git("${repo}" commit -q --allow-empty -m third)
expect("${repo}" "1.0.0-dev" "v1.0.0-2-g${HASH}")
file(WRITE "${repo}/tracked.txt" "three\n")
expect("${repo}" "1.0.0-dev-dirty" "v1.0.0-2-g${HASH}-dirty")
git("${repo}" checkout -q -- tracked.txt)

# A tag that is not reachable from HEAD is not the release.
git("${repo}" checkout -q -b side v1.0.0)
git("${repo}" commit -q --allow-empty -m side)
git("${repo}" tag -d v1.0.0)
git("${repo}" tag v1.0.0 HEAD)
git("${repo}" checkout -q --detach HEAD~1)
expect("${repo}" "1.0.0-dev" "${HASH}")

# A shallow clone without tags cannot establish the distance.
set(clone "${root}/clone")
git("${root}" clone -q --depth 1 --no-tags "file://${repo}" "${clone}")
expect("${clone}" "1.0.0-dev" "${HASH}")

# Exported sources and a missing Git executable never claim a release.
file(MAKE_DIRECTORY "${root}/export")
expect("${root}/export" "1.0.0-unknown" "unknown")
mitten_build_version("1.0.0" "${repo}" "" no_git no_git_revision)
if(NOT no_git STREQUAL "1.0.0-unknown" OR NOT no_git_revision STREQUAL "unknown")
    message(FATAL_ERROR "Expected an unknown version without Git, got ${no_git} / ${no_git_revision}")
endif()

# Generation is content-stable: unchanged metadata leaves the file untouched, changed metadata refreshes it.
git("${repo}" checkout -q --detach HEAD)
# The generator reads its template from the source directory. An untracked copy keeps the fixture clean.
file(COPY "${template}" DESTINATION "${repo}/src")
set(generated "${root}/generated/build_info.cpp")
function(generate)
    execute_process(
        COMMAND "${CMAKE_COMMAND}" "-DMITTEN_SOURCE_DIR=${repo}" "-DMITTEN_BUILD_INFO_SOURCE=${generated}"
            -DMITTEN_VERSION=1.0.0 -DMITTEN_BUILD_TYPE=Test "-DMITTEN_COMPILER_NAME=Test" -DMITTEN_COMPILER_VERSION=1
            "-DGIT_EXECUTABLE=${GIT_EXECUTABLE}" -P "${generator}"
        RESULT_VARIABLE status ERROR_VARIABLE error
    )
    if(NOT status EQUAL 0)
        message(FATAL_ERROR "Generation failed: ${error}")
    endif()
endfunction()
generate()
file(TIMESTAMP "${generated}" first "%s")
file(READ "${generated}" first_content)
execute_process(COMMAND "${CMAKE_COMMAND}" -E sleep 1.1)
generate()
file(TIMESTAMP "${generated}" second "%s")
if(NOT first STREQUAL second)
    message(FATAL_ERROR "Unchanged metadata rewrote the generated source")
endif()
if(first_content MATCHES "Build time" OR NOT first_content MATCHES "Revision +[0-9a-f]+")
    message(FATAL_ERROR "Unexpected generated build information\n${first_content}")
endif()
git("${repo}" commit -q --allow-empty -m fourth)
generate()
file(READ "${generated}" changed_content)
if(changed_content STREQUAL first_content)
    message(FATAL_ERROR "A new commit did not refresh the generated source")
endif()
file(REMOVE_RECURSE "${root}")
