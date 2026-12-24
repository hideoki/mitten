add_executable(mitten_transcript_bench transcript_bench.cpp)
target_link_libraries(mitten_transcript_bench PRIVATE mitten_tui_support glaze::glaze)
target_compile_options(mitten_transcript_bench PRIVATE $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-Wall;-Wextra;-Wpedantic>)

add_executable(mitten_manager_latency_bench manager_latency_bench.cpp)
target_link_libraries(mitten_manager_latency_bench PRIVATE mitten_core)
target_compile_options(mitten_manager_latency_bench PRIVATE $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-Wall;-Wextra;-Wpedantic>)
