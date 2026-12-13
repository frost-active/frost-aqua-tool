# Host unit tests for aqua_core. Runs on any PC with a C compiler:
#   cmake -S firmware/test/host -B build/host && cmake --build build/host && ctest --test-dir build/host
cmake_minimum_required(VERSION 3.16)
project(aqua_host_tests C)
set(CMAKE_C_STANDARD 11)
add_subdirectory(../../components/aqua_core aqua_core)
add_executable(test_core test_core.c)
target_link_libraries(test_core aqua_core)
target_compile_options(test_core PRIVATE -Wall -Wextra -Werror -fsanitize=address,undefined)
target_link_options(test_core PRIVATE -fsanitize=address,undefined)
enable_testing()
add_test(NAME core COMMAND test_core)
