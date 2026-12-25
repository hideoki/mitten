add_executable(mitten_tests
    acp_v1_test.cpp
    acp_v1_turn_test.cpp
    acp_v2_test.cpp
    activity_tracker_test.cpp
    agent_config_test.cpp
    byte_frame_queue_test.cpp
    event_trace_test.cpp
    json_rpc_test.cpp
    line_diff_test.cpp
    markdown_link_test.cpp
    prompt_attachment_test.cpp
    prompt_editor_test.cpp
    prompt_file_test.cpp
    prompt_history_test.cpp
    prompt_snippet_test.cpp
    scheduled_prompt_test.cpp
    session_manager_test.cpp
    session_publication_store_test.cpp
    stdio_transport_test.cpp
    terminal_text_filter_test.cpp
    unique_queue_test.cpp
    working_directory_test.cpp
)
target_link_libraries(mitten_tests PRIVATE mitten_core glaze::glaze GTest::gtest_main)

# Every GoogleTest case gets exactly one layer label. The patterns below are disjoint: the unit filter is their
# complement. Suites that begin with AcpV1 or AcpV2 are protocol tests.
# Pass a single label to gtest_discover_tests: CMake 3.31 flattens a list in PROPERTIES, which drops the later labels and
# misaligns the properties after them.
set(MITTEN_PROTOCOL_SUITES "JsonRpc.*:AcpV1*:AcpV2*")
set(MITTEN_INTEGRATION_SUITES
    "SessionManager.*:StdioTransport.*:ProtocolLog.*:PromptArchiveTest.*:PromptEditor.*")
gtest_discover_tests(mitten_tests TEST_FILTER "${MITTEN_PROTOCOL_SUITES}"
    TEST_LIST mitten_protocol_tests PROPERTIES LABELS protocol)
gtest_discover_tests(mitten_tests TEST_FILTER "${MITTEN_INTEGRATION_SUITES}"
    TEST_LIST mitten_integration_tests PROPERTIES LABELS integration)
gtest_discover_tests(mitten_tests TEST_FILTER "-${MITTEN_PROTOCOL_SUITES}:${MITTEN_INTEGRATION_SUITES}"
    TEST_LIST mitten_unit_tests PROPERTIES LABELS unit)

add_executable(mitten_tui_tests
    tui_commands_test.cpp
    tui_form_editor_test.cpp
    tui_quota_test.cpp
    tui_review_coverage_test.cpp
    tui_single_flight_test.cpp
    tui_style_test.cpp
    tui_transcript_test.cpp
    tui_view_context_test.cpp
)
target_link_libraries(mitten_tui_tests PRIVATE mitten_tui_form GTest::gtest_main)
gtest_discover_tests(mitten_tui_tests PROPERTIES LABELS unit)

add_test(NAME Mitten.BuildInfo
    COMMAND "${CMAKE_COMMAND}"
        "-DMITTEN_EXECUTABLE=$<TARGET_FILE:mitten>"
        "-DMITTEN_EXPECTED_COMPILER=${MITTEN_COMPILER_NAME} ${CMAKE_CXX_COMPILER_VERSION}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/build_info_test.cmake"
)
set_tests_properties(Mitten.BuildInfo PROPERTIES LABELS integration)

# Configures, builds, and runs a separate project that sees only libs/queues.
add_test(NAME Queues.ExternalConsumer
    COMMAND "${CMAKE_CTEST_COMMAND}"
        --build-and-test "${CMAKE_CURRENT_SOURCE_DIR}/queues_consumer" "${CMAKE_CURRENT_BINARY_DIR}/queues_consumer"
        --build-generator "${CMAKE_GENERATOR}"
        --build-makeprogram "${CMAKE_MAKE_PROGRAM}"
        --build-options
            "-DCMAKE_CXX_COMPILER=${CMAKE_CXX_COMPILER}"
            "-DMITTEN_QUEUES_DIR=${PROJECT_SOURCE_DIR}/libs/queues"
        --test-command queues_consumer
)
set_tests_properties(Queues.ExternalConsumer PROPERTIES LABELS integration TIMEOUT 60)

if(GIT_FOUND)
    add_test(NAME BuildVersion.DisplayVersion
        COMMAND "${CMAKE_COMMAND}"
            "-DGIT_EXECUTABLE=${GIT_EXECUTABLE}"
            "-DMITTEN_TEST_DIRECTORY=${CMAKE_CURRENT_BINARY_DIR}/build_version_fixture"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/build_version_test.cmake"
    )
    set_tests_properties(BuildVersion.DisplayVersion PROPERTIES LABELS unit)
endif()

find_package(Python3 QUIET COMPONENTS Interpreter)
# Screen-level PTY checks decode the terminal with pyte, a test and developer dependency pinned in tests/requirements.txt.
# CI turns MITTEN_REQUIRE_PYTE on so that these regressions cannot be skipped silently.
option(MITTEN_REQUIRE_PYTE "Fail to configure when the test Python interpreter cannot import pyte" OFF)
set(MITTEN_PYTE_TESTS
    TestSupport.PtyScreen
    Mitten.TuiCheck
    Mitten.SessionKeybindings
    Mitten.MultiSession.SessionSettings.v1
    Mitten.MultiSession.SessionSettings.v2
    Mitten.MultiSession.DedicatedLifecycle
    Mitten.MultiSession.DirectorySelection
    Mitten.MultiSession.Launchers
    Mitten.MultiSession.SwitcherRestart
    Mitten.MultiSession.QuitIdleConfirmation
    Mitten.MultiSession.CatalogSearch
    Mitten.MultiSession.BackgroundNotices
    Mitten.MultiSession.Matrix.v1.per-session
    Mitten.MultiSession.Matrix.v2.shared
    Mitten.MultiSession.Matrix.v2.per-session
    Mitten.TranscriptDetails)
if(Python3_Interpreter_FOUND)
    # The scripted-agent fixture checks need no executable or terminal, so they run with the unit tests.
    add_test(NAME AcpFixture.Controls
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/acp_fixture_test.py")
    set_tests_properties(AcpFixture.Controls PROPERTIES LABELS unit TIMEOUT 20)

    # These tests run Tui in-process against a scripted agent, without a terminal.
    add_executable(mitten_tui_app_tests tui_app_test.cpp tui_harness.cpp)
    target_link_libraries(mitten_tui_app_tests PRIVATE mitten_tui_app GTest::gtest_main)
    target_compile_definitions(mitten_tui_app_tests PRIVATE
        MITTEN_TEST_PYTHON="${Python3_EXECUTABLE}"
        MITTEN_TEST_AGENT="${PROJECT_SOURCE_DIR}/tools/tui_check_agent.py")
    gtest_discover_tests(mitten_tui_app_tests PROPERTIES LABELS integration TIMEOUT 30)

    execute_process(
        COMMAND "${Python3_EXECUTABLE}" -c "import importlib.metadata, pyte; print(importlib.metadata.version('pyte'))"
        RESULT_VARIABLE MITTEN_PYTE_IMPORT OUTPUT_VARIABLE MITTEN_PYTE_VERSION
        OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
    if(MITTEN_PYTE_IMPORT EQUAL 0)
        set(MITTEN_PYTE_FOUND TRUE)
    else()
        set(MITTEN_PYTE_FOUND FALSE)
        set(MITTEN_PYTE_VERSION "missing")
        string(CONCAT MITTEN_PYTE_HINT "${Python3_EXECUTABLE} cannot import pyte. Install "
            "${CMAKE_CURRENT_SOURCE_DIR}/requirements.txt into that interpreter or configure with "
            "-DPython3_EXECUTABLE=<interpreter with pyte>")
        if(MITTEN_REQUIRE_PYTE)
            message(FATAL_ERROR "MITTEN_REQUIRE_PYTE is ON, but ${MITTEN_PYTE_HINT}.")
        endif()
        string(REPLACE ";" ", " MITTEN_PYTE_TEST_LIST "${MITTEN_PYTE_TESTS}")
        message(WARNING "${MITTEN_PYTE_HINT}. Not registering: ${MITTEN_PYTE_TEST_LIST}.")
    endif()

    if(MITTEN_PYTE_FOUND)
        add_test(NAME TestSupport.PtyScreen
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/pty_screen_test.py")
        set_tests_properties(TestSupport.PtyScreen PROPERTIES TIMEOUT 30 LABELS unit
            ENVIRONMENT "MITTEN_PTY_LOG_DIR=${CMAKE_CURRENT_BINARY_DIR}/pty-logs/TestSupport.PtyScreen")

        add_test(NAME Mitten.TuiCheck
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tui_check_test.py" "$<TARGET_FILE:mitten>")
        set_tests_properties(Mitten.TuiCheck PROPERTIES TIMEOUT 40)
    endif()

    add_test(NAME Mitten.PromptKeybindings
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tui_keybindings_test.py" "$<TARGET_FILE:mitten>")
    set_tests_properties(Mitten.PromptKeybindings PROPERTIES TIMEOUT 30)

    add_test(NAME Mitten.PrefixKeyHints
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tui_keybindings_test.py"
            "$<TARGET_FILE:mitten>" --prefix-hints)
    set_tests_properties(Mitten.PrefixKeyHints PROPERTIES TIMEOUT 25)

    add_test(NAME Mitten.PersistentPromptHistory
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tui_keybindings_test.py"
            "$<TARGET_FILE:mitten>" --prompt-history)
    set_tests_properties(Mitten.PersistentPromptHistory PROPERTIES TIMEOUT 30)

    add_test(NAME Mitten.PromptFile
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tui_keybindings_test.py"
            "$<TARGET_FILE:mitten>" --prompt-file)
    set_tests_properties(Mitten.PromptFile PROPERTIES TIMEOUT 40)

    add_test(NAME Mitten.TextInputKeybindings
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tui_keybindings_test.py"
            "$<TARGET_FILE:mitten>" --text-inputs)
    set_tests_properties(Mitten.TextInputKeybindings PROPERTIES TIMEOUT 25)
    add_test(NAME Mitten.EventTrace
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tui_keybindings_test.py"
            "$<TARGET_FILE:mitten>" --event-trace)
    set_tests_properties(Mitten.EventTrace PROPERTIES TIMEOUT 20)

    add_test(NAME Mitten.SessionWorkspaceRoots
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tui_keybindings_test.py"
            "$<TARGET_FILE:mitten>" --workspace-roots)
    set_tests_properties(Mitten.SessionWorkspaceRoots PROPERTIES TIMEOUT 30)

    if(GIT_FOUND)
        add_test(NAME Mitten.WorkspaceFileSearch
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tui_keybindings_test.py"
                "$<TARGET_FILE:mitten>" --file-search)
        set_tests_properties(Mitten.WorkspaceFileSearch PROPERTIES TIMEOUT 30)
    endif()

    foreach(version IN ITEMS 1 2)
        add_test(NAME Mitten.MultiSession.PermissionReview.v${version}
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tui_multi_session_test.py"
                "$<TARGET_FILE:mitten>" permission-review "${version}")
        set_tests_properties(Mitten.MultiSession.PermissionReview.v${version} PROPERTIES TIMEOUT 30)

        add_test(NAME Mitten.SessionSystemPrompts.v${version}
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tui_keybindings_test.py"
                "$<TARGET_FILE:mitten>" --system-prompts "${version}")
        set_tests_properties(Mitten.SessionSystemPrompts.v${version} PROPERTIES TIMEOUT 30)
    endforeach()

    # Shared UI flows run on one ACP version. The protocol tests cover each version's wire behavior.
    add_test(NAME Mitten.PromptAttachmentShortcut
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tui_keybindings_test.py"
            "$<TARGET_FILE:mitten>" --attachment)
    set_tests_properties(Mitten.PromptAttachmentShortcut PROPERTIES TIMEOUT 20)

    if(MITTEN_PYTE_FOUND)
        add_test(NAME Mitten.SessionKeybindings
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tui_keybindings_test.py"
                "$<TARGET_FILE:mitten>" --settings)
        set_tests_properties(Mitten.SessionKeybindings PROPERTIES TIMEOUT 30)

        add_test(NAME Mitten.MultiSession.Launchers
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tui_multi_session_test.py"
                "$<TARGET_FILE:mitten>" launchers)
        set_tests_properties(Mitten.MultiSession.Launchers PROPERTIES TIMEOUT 25)

        add_test(NAME Mitten.TranscriptDetails
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tui_details_test.py" "$<TARGET_FILE:mitten>")
        set_tests_properties(Mitten.TranscriptDetails PROPERTIES TIMEOUT 20)
    endif()

    if(MITTEN_PYTE_FOUND AND GIT_FOUND)
        add_test(NAME Mitten.MultiSession.DirectorySelection
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tui_multi_session_test.py"
                "$<TARGET_FILE:mitten>" directory-selection)
        set_tests_properties(Mitten.MultiSession.DirectorySelection PROPERTIES TIMEOUT 30)
    endif()

    add_test(NAME Mitten.MultiSession.SharedWorkflow
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tui_multi_session_test.py" "$<TARGET_FILE:mitten>")
    set_tests_properties(Mitten.MultiSession.SharedWorkflow PROPERTIES TIMEOUT 60)

    add_test(NAME Mitten.MultiSession.V2Permissions
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tui_multi_session_test.py"
            "$<TARGET_FILE:mitten>" v2-permissions)
    set_tests_properties(Mitten.MultiSession.V2Permissions PROPERTIES TIMEOUT 30)

    add_test(NAME Mitten.MultiSession.ScheduledPrompts
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tui_multi_session_test.py"
            "$<TARGET_FILE:mitten>" scheduled-prompts)
    set_tests_properties(Mitten.MultiSession.ScheduledPrompts PROPERTIES TIMEOUT 60)

    add_test(NAME Mitten.MultiSession.AttachmentQueue
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tui_multi_session_test.py"
            "$<TARGET_FILE:mitten>" attachment-queue)
    set_tests_properties(Mitten.MultiSession.AttachmentQueue PROPERTIES TIMEOUT 30)

    if(MITTEN_PYTE_FOUND)
        add_test(NAME Mitten.MultiSession.DedicatedLifecycle
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tui_multi_session_test.py"
                "$<TARGET_FILE:mitten>" dedicated)
        set_tests_properties(Mitten.MultiSession.DedicatedLifecycle PROPERTIES TIMEOUT 60)
    endif()

    add_test(NAME Mitten.MultiSession.CatalogIsolation
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tui_multi_session_test.py"
            "$<TARGET_FILE:mitten>" catalog-isolation)
    set_tests_properties(Mitten.MultiSession.CatalogIsolation PROPERTIES TIMEOUT 30)

    add_test(NAME Mitten.MultiSession.CombinedCatalogInteractions
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tui_multi_session_test.py"
            "$<TARGET_FILE:mitten>" combined-catalog-interactions)
    set_tests_properties(Mitten.MultiSession.CombinedCatalogInteractions PROPERTIES TIMEOUT 30)

    add_test(NAME Mitten.MultiSession.CatalogDuringTurnForm
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tui_multi_session_test.py"
            "$<TARGET_FILE:mitten>" catalog-during-turn-form)
    set_tests_properties(Mitten.MultiSession.CatalogDuringTurnForm PROPERTIES TIMEOUT 30)

    add_test(NAME Mitten.MultiSession.ContextualForm
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tui_multi_session_test.py"
            "$<TARGET_FILE:mitten>" contextual-form)
    set_tests_properties(Mitten.MultiSession.ContextualForm PROPERTIES TIMEOUT 30)

    add_test(NAME Mitten.MultiSession.RenameSessions
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tui_multi_session_test.py"
            "$<TARGET_FILE:mitten>" rename-sessions)
    set_tests_properties(Mitten.MultiSession.RenameSessions PROPERTIES TIMEOUT 30)

    if(MITTEN_PYTE_FOUND)
        add_test(NAME Mitten.MultiSession.SwitcherRestart
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tui_multi_session_test.py"
                "$<TARGET_FILE:mitten>" switcher-restart)
        set_tests_properties(Mitten.MultiSession.SwitcherRestart PROPERTIES TIMEOUT 30)
    endif()

    add_test(NAME Mitten.MultiSession.RestartSavedTarget
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tui_multi_session_test.py"
            "$<TARGET_FILE:mitten>" restart-saved-target)
    set_tests_properties(Mitten.MultiSession.RestartSavedTarget PROPERTIES TIMEOUT 30)

    add_test(NAME Mitten.MultiSession.CloseRejectedStartupLoad
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tui_multi_session_test.py"
            "$<TARGET_FILE:mitten>" close-rejected-startup-load)
    set_tests_properties(Mitten.MultiSession.CloseRejectedStartupLoad PROPERTIES TIMEOUT 30)

    add_test(NAME Mitten.MultiSession.ForceRestart
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tui_multi_session_test.py"
            "$<TARGET_FILE:mitten>" force-restart)
    set_tests_properties(Mitten.MultiSession.ForceRestart PROPERTIES TIMEOUT 30)

    add_test(NAME Mitten.MultiSession.PendingClose
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tui_multi_session_test.py"
            "$<TARGET_FILE:mitten>" pending-close)
    set_tests_properties(Mitten.MultiSession.PendingClose PROPERTIES TIMEOUT 30)

    add_test(NAME Mitten.MultiSession.EchoLinePriority
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tui_multi_session_test.py"
            "$<TARGET_FILE:mitten>" echo-line-priority 80 notice)
    set_tests_properties(Mitten.MultiSession.EchoLinePriority PROPERTIES TIMEOUT 30)

    add_test(NAME Mitten.MultiSession.QuitConfirmation
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tui_multi_session_test.py"
            "$<TARGET_FILE:mitten>" quit-confirmation)
    set_tests_properties(Mitten.MultiSession.QuitConfirmation PROPERTIES TIMEOUT 30)

    if(MITTEN_PYTE_FOUND)
        add_test(NAME Mitten.MultiSession.QuitIdleConfirmation
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tui_multi_session_test.py"
                "$<TARGET_FILE:mitten>" quit-idle-confirmation)
        set_tests_properties(Mitten.MultiSession.QuitIdleConfirmation PROPERTIES TIMEOUT 30)
    endif()

    add_test(NAME Mitten.MultiSession.QuitWaitingConfirmation
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tui_multi_session_test.py"
            "$<TARGET_FILE:mitten>" quit-waiting-confirmation)
    set_tests_properties(Mitten.MultiSession.QuitWaitingConfirmation PROPERTIES TIMEOUT 30)

    if(MITTEN_PYTE_FOUND)
        add_test(NAME Mitten.MultiSession.CatalogSearch
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tui_multi_session_test.py"
                "$<TARGET_FILE:mitten>" catalog-search)
        set_tests_properties(Mitten.MultiSession.CatalogSearch PROPERTIES TIMEOUT 30)

        add_test(NAME Mitten.MultiSession.BackgroundNotices
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tui_multi_session_test.py"
                "$<TARGET_FILE:mitten>" background-notices)
        set_tests_properties(Mitten.MultiSession.BackgroundNotices PROPERTIES TIMEOUT 30)
    endif()

    add_test(NAME Mitten.MultiSession.CombinedSwitcher
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tui_multi_session_test.py"
            "$<TARGET_FILE:mitten>" combined-switcher)
    set_tests_properties(Mitten.MultiSession.CombinedSwitcher PROPERTIES TIMEOUT 30)

    # See the matrix scenario for what each run covers.
    if(MITTEN_PYTE_FOUND)
        foreach(variant IN ITEMS "1;per-session" "2;shared" "2;per-session")
            list(GET variant 0 version)
            list(GET variant 1 mode)
            add_test(NAME Mitten.MultiSession.Matrix.v${version}.${mode}
                COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tui_multi_session_test.py"
                    "$<TARGET_FILE:mitten>" matrix "${version}" "${mode}")
            set_tests_properties(Mitten.MultiSession.Matrix.v${version}.${mode} PROPERTIES TIMEOUT 30)
        endforeach()
    endif()

    if(MITTEN_PYTE_FOUND)
        foreach(version IN ITEMS 1 2)
            add_test(NAME Mitten.MultiSession.SessionSettings.v${version}
                COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tui_multi_session_test.py"
                    "$<TARGET_FILE:mitten>" session-settings "${version}")
            set_tests_properties(Mitten.MultiSession.SessionSettings.v${version} PROPERTIES TIMEOUT 30)
        endforeach()
    endif()

    foreach(mode IN ITEMS restart background auth)
        add_test(NAME Mitten.AgentJobControl.${mode}
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tui_job_control_test.py"
                "$<TARGET_FILE:mitten>" "${mode}")
        set_tests_properties(Mitten.AgentJobControl.${mode} PROPERTIES TIMEOUT 30)
    endforeach()

    foreach(mode IN ITEMS editor pager links editor-screen editor-tty editor-failure editor-interrupt)
        add_test(NAME Mitten.ExternalTerminal.${mode}
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tui_external_terminal_test.py"
                "$<TARGET_FILE:mitten>" "${mode}"
        )
        set_tests_properties(Mitten.ExternalTerminal.${mode} PROPERTIES TIMEOUT 20)
    endforeach()

    add_test(NAME Mitten.UrlReview
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tui_url_review_test.py" "$<TARGET_FILE:mitten>")
    set_tests_properties(Mitten.UrlReview PROPERTIES TIMEOUT 20)

    foreach(spinner IN ITEMS braille line circle)
        add_test(NAME Mitten.Spinner.${spinner}
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tui_spinner_test.py"
                "$<TARGET_FILE:mitten>" "${spinner}"
        )
        set_tests_properties(Mitten.Spinner.${spinner} PROPERTIES TIMEOUT 20)
    endforeach()
    add_test(NAME Mitten.Spinner.Monochrome
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tui_spinner_test.py"
            "$<TARGET_FILE:mitten>" braille monochrome)
    set_tests_properties(Mitten.Spinner.Monochrome PROPERTIES TIMEOUT 20)

    set(MITTEN_SMOKE_TESTS
        Mitten.PromptKeybindings
        Mitten.MultiSession.DedicatedLifecycle
        Mitten.MultiSession.Matrix.v2.shared
        Mitten.AgentJobControl.restart
        Mitten.ExternalTerminal.editor-screen)
    set(MITTEN_PLATFORM_SENSITIVE_PATTERN
        "^Mitten[.](AgentJobControl[.]|ExternalTerminal[.]|Spinner[.]braille$|Spinner[.]Monochrome$|MultiSession[.]Matrix[.]v2[.]shared$|PromptKeybindings$|TextInputKeybindings$|PrefixKeyHints$|PromptFile$|TranscriptDetails$)")

    get_property(terminal_tests DIRECTORY PROPERTY TESTS)
    list(FILTER terminal_tests INCLUDE REGEX "^Mitten[.]")
    list(REMOVE_ITEM terminal_tests Mitten.BuildInfo)
    list(LENGTH terminal_tests mitten_pty_test_count)
    message(STATUS "Mitten PTY tests: ${mitten_pty_test_count} (Python3 ${Python3_VERSION}, Git found: ${GIT_FOUND}, "
        "pyte: ${MITTEN_PYTE_VERSION})")
    foreach(test_name IN LISTS terminal_tests)
        if(test_name MATCHES "^Mitten[.]")
            if(NOT test_name STREQUAL "Mitten.BuildInfo")
                set_property(TEST "${test_name}" APPEND PROPERTY LABELS pty)
            endif()
            if(test_name IN_LIST MITTEN_SMOKE_TESTS)
                set_property(TEST "${test_name}" APPEND PROPERTY LABELS smoke)
            endif()
            if(test_name MATCHES "${MITTEN_PLATFORM_SENSITIVE_PATTERN}")
                set_property(TEST "${test_name}" APPEND PROPERTY LABELS platform-sensitive)
            endif()
            set_property(TEST "${test_name}" APPEND PROPERTY ENVIRONMENT
                "XDG_STATE_HOME=${CMAKE_CURRENT_BINARY_DIR}/state/${test_name}"
                "MITTEN_PTY_LOG_DIR=${CMAKE_CURRENT_BINARY_DIR}/pty-logs/${test_name}")
        endif()
    endforeach()
else()
    message(WARNING "Python 3 not found: PTY tests are not registered")
endif()
