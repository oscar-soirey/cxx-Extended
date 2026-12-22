# Builds the CMake example with a cxxe compiled in the same build, the way a
# project embedding the repository (add_subdirectory, FetchContent) would.
#
#   cmake -S Tests/cmake -B build-cmake && cmake --build build-cmake && ctest --test-dir build-cmake
cmake_minimum_required(VERSION 3.24)
project(CxxeEmbedded LANGUAGES C CXX)

set(ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../..")
add_subdirectory("${ROOT}/Compiler" cxxe)
list(APPEND CMAKE_MODULE_PATH "${ROOT}/CMake")
include(CXXE)

enable_testing()
add_subdirectory("${ROOT}/CMake/example" example)
