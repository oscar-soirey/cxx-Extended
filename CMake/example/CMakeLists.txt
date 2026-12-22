cmake_minimum_required(VERSION 3.24)
project(CxxeExample LANGUAGES CXX)

# Without CXXEToolchain.cmake:
#   list(APPEND CMAKE_MODULE_PATH "<cxxe>/CMake")
#   include(CXXE)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

cxxe_add_library(player STATIC
    src/player.cppe
    INCLUDE_DIRS include
)

cxxe_add_executable(example
    src/main.cppe
    src/banner.cpp
    INCLUDE_DIRS include
)
target_link_libraries(example PRIVATE player)

enable_testing()
add_test(NAME example COMMAND example)
