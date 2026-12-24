# Derives the display version and the source revision from the base version and the Git history.
#
# Version:  <base>          clean checkout of v<base>
#           <base>-dev      any other revision, including an unavailable tag or history
#           <base>-unknown  no usable Git metadata
#           ...-dirty       tracked working-tree or index modifications
# Revision: git describe --tags --long of v<base> (commit distance and hash), a bare short hash when that tag is
#           unreachable, "unknown" without Git metadata, plus -dirty for tracked modifications.
function(mitten_build_version base source_dir git_executable version_output revision_output)
    if(NOT git_executable OR NOT EXISTS "${source_dir}/.git")
        set(${version_output} "${base}-unknown" PARENT_SCOPE)
        set(${revision_output} "unknown" PARENT_SCOPE)
        return()
    endif()
    execute_process(
        COMMAND "${git_executable}" rev-parse --verify --quiet "--short=12" HEAD
        WORKING_DIRECTORY "${source_dir}"
        RESULT_VARIABLE head_status
        OUTPUT_VARIABLE head
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_QUIET
    )
    if(NOT head_status EQUAL 0 OR "${head}" STREQUAL "")
        set(${version_output} "${base}-unknown" PARENT_SCOPE)
        set(${revision_output} "unknown" PARENT_SCOPE)
        return()
    endif()

    # Only the exact release tag for the base version counts. An unrelated tag never supplies a distance.
    set(version "${base}-dev")
    set(revision "${head}")
    execute_process(
        COMMAND "${git_executable}" describe --tags --long --abbrev=12 "--match=v${base}"
        WORKING_DIRECTORY "${source_dir}"
        RESULT_VARIABLE describe_status
        OUTPUT_VARIABLE described
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_QUIET
    )
    if(describe_status EQUAL 0 AND described MATCHES "^v${base}-([0-9]+)-g[0-9a-f]+$")
        set(revision "${described}")
        if(CMAKE_MATCH_1 EQUAL 0)
            set(version "${base}")
        endif()
    endif()

    execute_process(
        COMMAND "${git_executable}" status --porcelain --untracked-files=no
        WORKING_DIRECTORY "${source_dir}"
        RESULT_VARIABLE status_result
        OUTPUT_VARIABLE changes
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_QUIET
    )
    if(status_result EQUAL 0 AND NOT "${changes}" STREQUAL "")
        string(APPEND version "-dirty")
        string(APPEND revision "-dirty")
    endif()
    set(${version_output} "${version}" PARENT_SCOPE)
    set(${revision_output} "${revision}" PARENT_SCOPE)
endfunction()
