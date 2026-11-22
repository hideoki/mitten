add_executable(mitten_tests
    acp_v1_test.cpp
    acp_v1_turn_test.cpp
    acp_v2_test.cpp
    agent_config_test.cpp
    json_rpc_test.cpp
    line_diff_test.cpp
    markdown_link_test.cpp
    prompt_attachment_test.cpp
    prompt_editor_test.cpp
    prompt_history_test.cpp
    prompt_snippet_test.cpp
    stdio_transport_test.cpp
    working_directory_test.cpp
)
target_link_libraries(mitten_tests PRIVATE mitten_core GTest::gtest_main)
gtest_discover_tests(mitten_tests)

add_test(NAME Mitten.BuildInfo
    COMMAND "${CMAKE_COMMAND}"
        "-DMITTEN_EXECUTABLE=$<TARGET_FILE:mitten>"
        "-DMITTEN_EXPECTED_COMPILER=${MITTEN_COMPILER_NAME} ${CMAKE_CXX_COMPILER_VERSION}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/build_info_test.cmake"
)
