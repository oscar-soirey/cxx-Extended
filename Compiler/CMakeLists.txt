cmake_minimum_required(VERSION 3.16)
project(cxxe VERSION 0.3.0 LANGUAGES C)

# Builds the cxxe compiler (C11, no dependency) and lays it out as it is
# installed: cxxe with the standard headers in stde/ next to it.
#
#   cmake -S Compiler -B build && cmake --build build
#   cmake --install build --prefix <dir>

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release)
endif()

file(GLOB_RECURSE CXXE_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/Src/*.c")

add_executable(cxxe ${CXXE_SOURCES})
target_include_directories(cxxe PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/Src")
set_target_properties(cxxe PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)

if(MSVC)
    target_compile_options(cxxe PRIVATE /W4)
    target_compile_definitions(cxxe PRIVATE _CRT_SECURE_NO_WARNINGS _CRT_NONSTDC_NO_WARNINGS)
else()
    target_compile_options(cxxe PRIVATE -Wall -Wextra)
endif()

option(CXXE_WARNINGS_AS_ERRORS "Fail on compiler warnings" OFF)
if(CXXE_WARNINGS_AS_ERRORS)
    target_compile_options(cxxe PRIVATE $<IF:$<BOOL:${MSVC}>,/WX,-Werror>)
endif()

add_custom_command(TARGET cxxe POST_BUILD
    COMMAND "${CMAKE_COMMAND}" -E copy_directory "${CMAKE_CURRENT_SOURCE_DIR}/stde" "$<TARGET_FILE_DIR:cxxe>/stde"
    VERBATIM)

# The CMake module looks for stde/ next to the executable.
install(TARGETS cxxe RUNTIME DESTINATION .)
install(DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/stde" DESTINATION .)
install(DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/../CMake" DESTINATION .
    PATTERN "example/build*" EXCLUDE)
