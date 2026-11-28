add_executable(mitten_transcript_bench
    transcript_bench.cpp
    ../src/tui_markdown.cpp
    ../src/tui_rows.cpp
    ../src/tui_style.cpp
    ../src/tui_tool_details.cpp
    ../src/tui_transcript.cpp
)
target_link_libraries(mitten_transcript_bench PRIVATE mitten_core ftxui::dom glaze::glaze)
target_compile_options(mitten_transcript_bench PRIVATE $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-Wall;-Wextra;-Wpedantic>)
