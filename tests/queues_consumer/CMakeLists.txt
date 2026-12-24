# A minimal external project that uses only libs/queues. It sets no C++ standard or include path of its own, so it
# also checks the usage requirements of mitten::queues.
cmake_minimum_required(VERSION 3.31)
project(mitten_queues_consumer LANGUAGES CXX)

add_subdirectory("${MITTEN_QUEUES_DIR}" mitten_queues)

add_executable(queues_consumer main.cpp)
target_link_libraries(queues_consumer PRIVATE mitten::queues)
