# Derives the display version from the base version and the Git history.
#
#   <base>                clean checkout of v<base>
#   <base>-dev.N          N commits after the reachable v<base> tag
#   <base>-dev            tag or history unavailable (unrelated tag, shallow clone)
#   <base>-unknown        no usable Git metadata
#   ...-dirty             tracked working-tree or index modifications
function(mitten_display_version base source_dir git_executable output)
    if(NOT git_executable OR NOT EXISTS "${source_dir}/.git")
        set(${output} "${base}-unknown" PARENT_SCOPE)
        return()
    endif()
    execute_process(
        COMMAND "${git_executable}" rev-parse --verify --quiet HEAD
        WORKING_DIRECTORY "${source_dir}"
        RESULT_VARIABLE head_status
        OUTPUT_QUIET ERROR_QUIET
    )
    if(NOT head_status EQUAL 0)
        set(${output} "${base}-unknown" PARENT_SCOPE)
        return()
    endif()

    # Only the exact release tag for the base version counts. --long keeps the distance for a checkout at the tag.
    set(version "${base}-dev")
    execute_process(
        COMMAND "${git_executable}" describe --tags --long "--match=v${base}"
        WORKING_DIRECTORY "${source_dir}"
        RESULT_VARIABLE describe_status
        OUTPUT_VARIABLE described
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_QUIET
    )
    if(describe_status EQUAL 0 AND described MATCHES "^v${base}-([0-9]+)-g")
        if(CMAKE_MATCH_1 EQUAL 0)
            set(version "${base}")
        else()
            set(version "${base}-dev.${CMAKE_MATCH_1}")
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
    endif()
    set(${output} "${version}" PARENT_SCOPE)
endfunction()
