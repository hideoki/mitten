# FTXUI 7.0.3 has no frame output hook. Patch the build's copy of App::Draw
# so the cursor and cells are sent in the same synchronized update.
block()
    set(app_source src/ftxui/component/app.cpp)
    get_target_property(component_sources component SOURCES)
    if(NOT app_source IN_LIST component_sources)
        message(FATAL_ERROR "FTXUI component source list changed. Review the synchronized output patch.")
    endif()

    set(app_path "${ftxui_SOURCE_DIR}/${app_source}")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${app_path}")
    file(READ "${app_path}" app)

    set(frame_start [=[  // Hide cursor to prevent flickering during reset.
  TerminalSend("\033[?25l");]=])
    set(frame_end [=[  TerminalSend(set_cursor_position_);
  TerminalFlush();]=])
    string(FIND "${app}" "${frame_start}" frame_start_index)
    string(FIND "${app}" "${frame_end}" frame_end_index)
    if(frame_start_index LESS 0 OR frame_end_index LESS frame_start_index)
        message(FATAL_ERROR "FTXUI frame output changed. Review the synchronized output patch.")
    endif()

    string(REPLACE "${frame_start}" [=[  TerminalSend("\033[?2026h");
  // Hide cursor to prevent flickering during reset.
  TerminalSend("\033[?25l");]=] app "${app}")
    string(REPLACE "${frame_end}" [=[  TerminalSend(set_cursor_position_);
  TerminalSend("\033[?2026l");
  TerminalFlush();]=] app "${app}")

    set(patched_app "${ftxui_BINARY_DIR}/mitten_app.cpp")
    file(CONFIGURE OUTPUT "${patched_app}" CONTENT "${app}" @ONLY)
    list(REMOVE_ITEM component_sources "${app_source}")
    set_property(TARGET component PROPERTY SOURCES "${component_sources}")
    target_sources(component PRIVATE "${patched_app}")
endblock()
