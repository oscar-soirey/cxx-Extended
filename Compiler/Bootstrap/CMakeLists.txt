cmake_minimum_required(VERSION 3.21)
project(cxxe_bootstrap VERSION 0.3.0 LANGUAGES C CXX)

# Builds cxxe with some of its parts written in C++Extended (see README.md).
#
#   cmake -S Compiler/Bootstrap -B build && cmake --build build && ctest --test-dir build

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release)
endif()
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Stage 0: the C compiler. It translates the C++Extended sources below.
get_filename_component(COMPILER_DIR "${CMAKE_CURRENT_SOURCE_DIR}/.." ABSOLUTE)
add_subdirectory("${COMPILER_DIR}" stage0)
list(APPEND CMAKE_MODULE_PATH "${COMPILER_DIR}/../CMake")
include(CXXE)

# Stage 1: each file of Src/ takes the place of the C file of the same name.
set(REWRITTEN Lexer/Lexer Ir/IrDump Runtime/RuntimeExport)
file(GLOB_RECURSE C_SOURCES CONFIGURE_DEPENDS "${COMPILER_DIR}/Src/*.c")
set(CPPE_SOURCES)
foreach(file IN LISTS REWRITTEN)
    list(REMOVE_ITEM C_SOURCES "${COMPILER_DIR}/Src/${file}.c")
    get_filename_component(name "${file}" NAME)
    list(APPEND CPPE_SOURCES "Src/${name}.cppe")
endforeach()

add_executable(cxxe-bootstrap ${C_SOURCES} ${CPPE_SOURCES})
target_include_directories(cxxe-bootstrap PRIVATE "${COMPILER_DIR}/Src")
set_target_properties(cxxe-bootstrap PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
cxxe_enable(cxxe-bootstrap)
add_custom_command(TARGET cxxe-bootstrap POST_BUILD
    COMMAND "${CMAKE_COMMAND}" -E copy_directory "${COMPILER_DIR}/stde" "$<TARGET_FILE_DIR:cxxe-bootstrap>/stde"
    VERBATIM)

# The C lexer under other names, next to the C++Extended one.
add_library(reference_lexer OBJECT "${COMPILER_DIR}/Src/Lexer/Lexer.c")
target_include_directories(reference_lexer PRIVATE "${COMPILER_DIR}/Src")
target_compile_definitions(reference_lexer PRIVATE lex_cpp=reference_lex_cpp tokens_free=reference_tokens_free
    tokens_link_brackets=reference_tokens_link_brackets)
add_executable(compare_lexers Src/CompareLexers.cppe Src/Lexer.cppe "${COMPILER_DIR}/Src/Core/Memory.c" $<TARGET_OBJECTS:reference_lexer>)
target_include_directories(compare_lexers PRIVATE "${COMPILER_DIR}/Src")
cxxe_enable(compare_lexers)

if(MSVC)
    foreach(target cxxe-bootstrap reference_lexer compare_lexers)
        target_compile_definitions(${target} PRIVATE _CRT_SECURE_NO_WARNINGS _CRT_NONSTDC_NO_WARNINGS)
    endforeach()
else()
    target_compile_options(cxxe-bootstrap PRIVATE -Wall -Wextra)
    target_compile_options(compare_lexers PRIVATE -Wall -Wextra)
endif()

enable_testing()
find_package(Python3 REQUIRED COMPONENTS Interpreter)
add_test(NAME same_tokens COMMAND compare_lexers "${COMPILER_DIR}" "${COMPILER_DIR}/../Tests" "${COMPILER_DIR}/../Examples")
# The compiler translates its own sources; this test proves that it writes
# the same C++ as the one that built it: rebuilding it would change nothing.
add_test(NAME same_compiler COMMAND Python3::Interpreter "${CMAKE_CURRENT_SOURCE_DIR}/compare_compilers.py"
    $<TARGET_FILE:cxxe> $<TARGET_FILE:cxxe-bootstrap>)
