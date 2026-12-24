# External projects add this directory without configuring Mitten itself. Keep dependency fetching, tests, and
# application build settings out of it.
cmake_minimum_required(VERSION 3.31)

add_library(mitten_queues INTERFACE)
add_library(mitten::queues ALIAS mitten_queues)
target_include_directories(mitten_queues INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_compile_features(mitten_queues INTERFACE cxx_std_23)
