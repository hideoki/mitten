execute_process(
    COMMAND "${MITTEN_EXECUTABLE}" --build-info
    RESULT_VARIABLE status
    OUTPUT_VARIABLE output
    ERROR_VARIABLE error
)
if(NOT status STREQUAL "0" OR NOT error STREQUAL "")
    message(FATAL_ERROR "mitten --build-info failed (${status})\n${error}")
endif()
if(NOT output MATCHES "^Project +mitten\nVersion +[^\n]+\n")
    message(FATAL_ERROR "Missing project and version\n${output}")
endif()
# The display version is the base version plus an optional -dev or -unknown and -dirty suffix.
if(NOT output MATCHES "^Project +mitten\nVersion +[0-9]+[.][0-9]+[.][0-9]+(-dev|-unknown)?(-dirty)?\nRevision +[^\n]+\nBranch +[^\n]+\nBuild type +[^\n]+\nCompiler ")
    message(FATAL_ERROR "Unexpected display version\n${output}")
endif()
string(FIND "${output}" "\nCompiler    ${MITTEN_EXPECTED_COMPILER}\n" compiler)
if(compiler EQUAL -1)
    message(FATAL_ERROR "Unexpected compiler information\n${output}")
endif()

execute_process(
    COMMAND "${MITTEN_EXECUTABLE}" -- --build-info
    RESULT_VARIABLE status
    OUTPUT_VARIABLE output
    ERROR_VARIABLE error
)
if(NOT status STREQUAL "1" OR NOT output STREQUAL "" OR NOT error MATCHES "requires an interactive terminal")
    message(FATAL_ERROR "Expected --build-info to be passed through as an agent argument\n${output}${error}")
endif()
