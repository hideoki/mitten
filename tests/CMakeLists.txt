add_executable(mitten_tests
    acp_v1_test.cpp
    acp_v1_turn_test.cpp
    acp_v2_test.cpp
    agent_config_test.cpp
    json_rpc_test.cpp
    line_diff_test.cpp
    prompt_attachment_test.cpp
    prompt_editor_test.cpp
    prompt_snippet_test.cpp
    stdio_transport_test.cpp
    vi_prompt_test.cpp
)
target_link_libraries(mitten_tests PRIVATE mitten_core GTest::gtest_main)
gtest_discover_tests(mitten_tests)
