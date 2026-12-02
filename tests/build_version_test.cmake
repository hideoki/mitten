# Checks mitten_display_version() against temporary local Git repositories. Requires -DGIT_EXECUTABLE.
include("${CMAKE_CURRENT_LIST_DIR}/../cmake/BuildVersion.cmake")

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

function(expect directory expected)
    mitten_display_version("1.0.0" "${directory}" "${GIT_EXECUTABLE}" actual)
    if(NOT actual STREQUAL expected)
        message(FATAL_ERROR "${directory}: expected ${expected} but got ${actual}")
    endif()
endfunction()

set(repo "${root}/repo")
file(MAKE_DIRECTORY "${repo}")
git("${repo}" init -q)
expect("${repo}" "1.0.0-unknown")  # No commits yet.

file(WRITE "${repo}/tracked.txt" "one\n")
git("${repo}" add tracked.txt)
git("${repo}" commit -q -m first)
expect("${repo}" "1.0.0-dev")  # No release tag.
git("${repo}" tag v2.0.0)
git("${repo}" tag v1.0.1)
git("${repo}" tag v0.9.0)
expect("${repo}" "1.0.0-dev")  # Unrelated and other-version tags do not count.

git("${repo}" tag v1.0.0)
expect("${repo}" "1.0.0")
file(WRITE "${repo}/untracked.txt" "x\n")
expect("${repo}" "1.0.0")  # Untracked files do not make the build dirty.
file(WRITE "${repo}/tracked.txt" "two\n")
expect("${repo}" "1.0.0-dirty")
git("${repo}" add tracked.txt)
expect("${repo}" "1.0.0-dirty")  # Staged modification.
git("${repo}" commit -q -m second)
expect("${repo}" "1.0.0-dev.1")
git("${repo}" commit -q --allow-empty -m third)
expect("${repo}" "1.0.0-dev.2")
file(WRITE "${repo}/tracked.txt" "three\n")
expect("${repo}" "1.0.0-dev.2-dirty")
git("${repo}" checkout -q -- tracked.txt)

# A tag that is not reachable from HEAD is not the release.
git("${repo}" checkout -q -b side v1.0.0)
git("${repo}" commit -q --allow-empty -m side)
git("${repo}" tag -d v1.0.0)
git("${repo}" tag v1.0.0 HEAD)
git("${repo}" checkout -q --detach HEAD~1)
expect("${repo}" "1.0.0-dev")

# A shallow clone without tags cannot establish the distance.
set(clone "${root}/clone")
git("${root}" clone -q --depth 1 --no-tags "file://${repo}" "${clone}")
expect("${clone}" "1.0.0-dev")

# Exported sources and a missing Git executable never claim a release.
file(MAKE_DIRECTORY "${root}/export")
expect("${root}/export" "1.0.0-unknown")
mitten_display_version("1.0.0" "${repo}" "" no_git)
if(NOT no_git STREQUAL "1.0.0-unknown")
    message(FATAL_ERROR "Expected an unknown version without Git, got ${no_git}")
endif()
file(REMOVE_RECURSE "${root}")
