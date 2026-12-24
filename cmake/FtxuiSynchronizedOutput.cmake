# FTXUI 7.0.3 has no frame output hook. Patch the build's copy of App::Draw
# to synchronize frame output and use a steady white cursor. The cursor is a block unless an element asks for the
# steady bar, which marks vi Insert mode. FTXUI's own input asks for the blinking shapes.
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
    set(cursor_shape "std::to_string(int(public_->cursor_.shape))")
    string(FIND "${app}" "${frame_start}" frame_start_index)
    string(FIND "${app}" "${frame_end}" frame_end_index)
    string(FIND "${app}" "${cursor_shape}" cursor_shape_index)
    if(frame_start_index LESS 0 OR cursor_shape_index LESS frame_start_index OR frame_end_index LESS cursor_shape_index)
        message(FATAL_ERROR "FTXUI frame output changed. Review the terminal output patch.")
    endif()

    string(REPLACE "${frame_start}" [=[  TerminalSend("\033[?2026h");
  // Hide cursor to prevent flickering during reset.
  TerminalSend("\033[?25l");]=] app "${app}")
    string(REPLACE "${frame_end}" [=[  TerminalSend(set_cursor_position_);
  TerminalSend("\033[?2026l");
  TerminalFlush();]=] app "${app}")
    string(REPLACE "${cursor_shape}" [=[std::to_string(int(
              public_->cursor_.shape == Screen::Cursor::Bar ? Screen::Cursor::Bar : Screen::Cursor::Block))]=]
           app "${app}")

    set(enter_alternate_screen [=[    enable({
        DECMode::kAlternateScreen,
    });]=])
    set(emergency_restore [=[        "\x1b[?1049l"  // Switch to normal screen buffer.]=])
    string(FIND "${app}" "${enter_alternate_screen}" alternate_screen_index)
    string(FIND "${app}" "${emergency_restore}" emergency_restore_index)
    if(alternate_screen_index LESS 0 OR emergency_restore_index LESS 0)
        message(FATAL_ERROR "FTXUI alternate screen setup changed. Review the cursor color patch.")
    endif()
    string(REPLACE "${enter_alternate_screen}" [=[    enable({
        DECMode::kAlternateScreen,
    });
    TerminalSend("\033]12;#ffffff\033\\");
    on_exit_functions.emplace([this] { TerminalSend("\033]112\033\\"); });]=] app "${app}")
    string(REPLACE "${emergency_restore}" [=[        "\x1b]112\x1b\\"  // Reset cursor color.
        "\x1b[?1049l"  // Switch to normal screen buffer.]=] app "${app}")

    set(patched_app "${ftxui_BINARY_DIR}/mitten_app.cpp")
    file(CONFIGURE OUTPUT "${patched_app}" CONTENT "${app}" @ONLY)
    list(REMOVE_ITEM component_sources "${app_source}")
    set_property(TARGET component PROPERTY SOURCES "${component_sources}")
    target_sources(component PRIVATE "${patched_app}")
endblock()
