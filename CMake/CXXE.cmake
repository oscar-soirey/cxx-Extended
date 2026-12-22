# CXXE.cmake
#
# CMake integration of cxxe, the C++Extended to C++ translator:
#   .cppe -> cxxe -> generated .cpp -> normal C++ compiler
#
# Public functions:
#   cxxe_add_executable(target [WIN32] [MACOSX_BUNDLE] [EXCLUDE_FROM_ALL]
#                       [OUTPUT_DIRECTORY dir] [INCLUDE_DIRS ...] [DEPENDS ...]
#                       sources...)
#   cxxe_add_library(target [STATIC|SHARED|MODULE] [EXCLUDE_FROM_ALL]
#                    [OUTPUT_DIRECTORY dir] [INCLUDE_DIRS ...] [DEPENDS ...]
#                    sources...)
#   cxxe_transform_sources(OUT_VAR SOURCES ... [OUTPUT_DIRECTORY dir]
#                          [INCLUDE_DIRS ...] [DEPENDS ...])
#   cxxe_enable_runtime(target)   for a target built from transformed sources
#
# The compiler is, in this order:
#   - the `cxxe` target, when Compiler/ is part of the build (add_subdirectory
#     or FetchContent);
#   - CXXE_EXECUTABLE, a path to cxxe;
#   - cxxe found next to this module's parent directory, or on PATH.
#
# CXXE headers (.hppe) may use every CXXE feature. Each .hppe listed in
# SOURCES, found in INCLUDE_DIRS or next to a .cppe source is translated to a
# .hpp in the generated tree (same relative layout), and `#include "x.hppe"`
# is emitted as `#include "x.hpp"`. The generated include directories are added
# to the target before the original ones.
#
# CXXE_INCLUDE_HEADERS_AS_DEPENDENCIES (default ON): headers found in
# INCLUDE_DIRS are dependencies of the translations.

include_guard(GLOBAL)

set(_CXXE_MODULE_DIR "${CMAKE_CURRENT_LIST_DIR}")

option(CXXE_INCLUDE_HEADERS_AS_DEPENDENCIES
       "Retranslate CXXE sources when a header of their include directories changes" ON)

# Sets CXXE_COMMAND (what custom commands run) and CXXE_STDE_DIR (standard
# headers) in the caller's scope.
function(_cxxe_find)
    if(TARGET cxxe)
        get_target_property(_source_dir cxxe SOURCE_DIR)
        set(CXXE_COMMAND cxxe PARENT_SCOPE)
        set(CXXE_STDE_DIR "${_source_dir}/stde" PARENT_SCOPE)
        return()
    endif()

    if(CXXE_EXECUTABLE AND NOT IS_ABSOLUTE "${CXXE_EXECUTABLE}")
        # Custom commands do not run in the source directory.
        get_filename_component(_absolute "${CXXE_EXECUTABLE}" ABSOLUTE BASE_DIR "${CMAKE_SOURCE_DIR}")
        set(CXXE_EXECUTABLE "${_absolute}" CACHE FILEPATH "Path to the cxxe executable" FORCE)
    endif()
    find_program(CXXE_EXECUTABLE NAMES cxxe HINTS "${_CXXE_MODULE_DIR}/.." DOC "Path to the cxxe executable")
    if(NOT CXXE_EXECUTABLE)
        message(FATAL_ERROR "cxxe not found: set CXXE_EXECUTABLE to its path or put it on PATH.")
    endif()
    if(NOT EXISTS "${CXXE_EXECUTABLE}")
        message(FATAL_ERROR "CXXE_EXECUTABLE does not exist: ${CXXE_EXECUTABLE}")
    endif()

    get_filename_component(_real "${CXXE_EXECUTABLE}" REALPATH)
    get_filename_component(_dir "${_real}" DIRECTORY)
    if(NOT IS_DIRECTORY "${_dir}/stde")
        message(FATAL_ERROR "The standard headers of cxxe are missing: ${_dir}/stde")
    endif()
    set(CXXE_COMMAND "${CXXE_EXECUTABLE}" PARENT_SCOPE)
    set(CXXE_STDE_DIR "${_dir}/stde" PARENT_SCOPE)
endfunction()

# Rule writing the runtime sources, once per directory: a custom command is
# only visible to the targets of its own directory.
function(_cxxe_prepare_runtime out_dir)
    _cxxe_find()
    set(_dir "${CMAKE_CURRENT_BINARY_DIR}/cxxe/runtime")
    get_property(_prepared DIRECTORY PROPERTY CXXE_RUNTIME_PREPARED)
    if(NOT _prepared)
        add_custom_command(
            OUTPUT "${_dir}/cxxe_runtime.cpp" "${_dir}/cxxe_runtime.hpp"
            COMMAND ${CXXE_COMMAND} runtime export "${_dir}"
            DEPENDS ${CXXE_COMMAND}
            COMMENT "CXXE: generating runtime sources"
            VERBATIM
        )
        set_property(DIRECTORY PROPERTY CXXE_RUNTIME_PREPARED TRUE)
    endif()
    set(${out_dir} "${_dir}" PARENT_SCOPE)
endfunction()

function(cxxe_enable_runtime target)
    if(NOT TARGET "${target}")
        message(FATAL_ERROR "cxxe_enable_runtime: target does not exist: ${target}")
    endif()

    # The runtime is compiled as part of the target itself.
    _cxxe_prepare_runtime(_runtime_dir)
    target_sources("${target}" PRIVATE
        "${_runtime_dir}/cxxe_runtime.cpp"
        "${_runtime_dir}/cxxe_runtime.hpp"
    )
    target_include_directories("${target}" PRIVATE "${_runtime_dir}")
    target_compile_features("${target}" PRIVATE cxx_std_17)
    # <ioutput> uses a thread.
    set(THREADS_PREFER_PTHREAD_FLAG ON)
    find_package(Threads QUIET)
    if(Threads_FOUND)
        target_link_libraries("${target}" PRIVATE Threads::Threads)
    endif()
endfunction()

function(_cxxe_collect_header_dependencies out_var include_dirs)
    set(_deps)
    if(CXXE_INCLUDE_HEADERS_AS_DEPENDENCIES)
        foreach(_inc IN LISTS include_dirs)
            if(IS_DIRECTORY "${_inc}")
                file(GLOB_RECURSE _headers CONFIGURE_DEPENDS
                    "${_inc}/*.he"
                    "${_inc}/*.h"
                    "${_inc}/*.hh"
                    "${_inc}/*.hpp"
                    "${_inc}/*.hxx"
                    "${_inc}/*.hppe")
                list(APPEND _deps ${_headers})
            endif()
        endforeach()
    endif()
    list(REMOVE_DUPLICATES _deps)
    set(${out_var} "${_deps}" PARENT_SCOPE)
endfunction()

function(cxxe_transform_sources OUT_VAR)
    if(OUT_VAR STREQUAL "")
        message(FATAL_ERROR "cxxe_transform_sources: missing output variable")
    endif()

    set(options)
    set(oneValueArgs OUTPUT_DIRECTORY)
    set(multiValueArgs SOURCES INCLUDE_DIRS DEPENDS)
    cmake_parse_arguments(PARSE_ARGV 1 ARG
        "${options}" "${oneValueArgs}" "${multiValueArgs}")

    if(ARG_UNPARSED_ARGUMENTS)
        message(FATAL_ERROR
            "cxxe_transform_sources: unexpected arguments: ${ARG_UNPARSED_ARGUMENTS}")
    endif()
    if(NOT ARG_SOURCES)
        message(FATAL_ERROR "cxxe_transform_sources: SOURCES is required")
    endif()

    _cxxe_find()

    if(ARG_OUTPUT_DIRECTORY)
        set(_output_dir "${ARG_OUTPUT_DIRECTORY}")
    else()
        set(_output_dir "${CMAKE_CURRENT_BINARY_DIR}/cxxe")
    endif()
    get_filename_component(_output_dir "${_output_dir}" ABSOLUTE BASE_DIR "${CMAKE_CURRENT_BINARY_DIR}")
    file(MAKE_DIRECTORY "${_output_dir}")

    set(_include_args)
    set(_absolute_include_dirs)

    foreach(_inc IN LISTS ARG_INCLUDE_DIRS)
        get_filename_component(_inc "${_inc}" ABSOLUTE BASE_DIR "${CMAKE_CURRENT_SOURCE_DIR}")
        list(APPEND _include_args -I "${_inc}")
        list(APPEND _absolute_include_dirs "${_inc}")
    endforeach()

    list(APPEND _include_args -I "${CXXE_STDE_DIR}")

    list(REMOVE_DUPLICATES _absolute_include_dirs)

    _cxxe_collect_header_dependencies(_header_deps "${_absolute_include_dirs}")

    # CXXE headers: explicit ones, those of the include directories and those
    # sitting next to .cppe sources.
    set(_all_sources)
    set(_hppe_dirs ${_absolute_include_dirs})
    foreach(_source IN LISTS ARG_SOURCES)
        get_filename_component(_abs_source "${_source}" ABSOLUTE BASE_DIR "${CMAKE_CURRENT_SOURCE_DIR}")
        list(APPEND _all_sources "${_abs_source}")
        get_filename_component(_ext "${_abs_source}" LAST_EXT)
        if(_ext STREQUAL ".cppe")
            get_filename_component(_src_dir "${_abs_source}" DIRECTORY)
            list(APPEND _hppe_dirs "${_src_dir}")
        endif()
    endforeach()
    list(REMOVE_DUPLICATES _hppe_dirs)
    foreach(_dir IN LISTS _hppe_dirs)
        if(IS_DIRECTORY "${_dir}")
            file(GLOB_RECURSE _found_hppe CONFIGURE_DEPENDS "${_dir}/*.hppe")
            list(APPEND _all_sources ${_found_hppe})
        endif()
    endforeach()
    list(REMOVE_DUPLICATES _all_sources)

    # Generated counterparts of the include directories, searched first.
    set(_generated_include_dirs "${_output_dir}")
    foreach(_inc IN LISTS _absolute_include_dirs)
        file(RELATIVE_PATH _inc_rel "${CMAKE_CURRENT_SOURCE_DIR}" "${_inc}")
        if(NOT _inc_rel MATCHES "^\\.\\." AND NOT IS_ABSOLUTE "${_inc_rel}")
            list(APPEND _generated_include_dirs "${_output_dir}/${_inc_rel}")
        endif()
    endforeach()

    set(_generated)
    foreach(_abs_source IN LISTS _all_sources)
        if(NOT EXISTS "${_abs_source}")
            message(FATAL_ERROR "CXXE source does not exist: ${_abs_source}")
        endif()

        get_filename_component(_ext "${_abs_source}" LAST_EXT)
        if(NOT _ext STREQUAL ".cppe" AND NOT _ext STREQUAL ".hppe")
            list(APPEND _generated "${_abs_source}")
            continue()
        endif()

        file(RELATIVE_PATH _rel "${CMAKE_CURRENT_SOURCE_DIR}" "${_abs_source}")
        # Sources outside the current source tree are given a stable hashed
        # directory so ../ paths can never escape the generated directory.
        if(_rel MATCHES "^\\.\\.")
            string(MD5 _hash "${_abs_source}")
            get_filename_component(_base "${_abs_source}" NAME_WE)
            set(_rel "external/${_hash}/${_base}${_ext}")
        endif()
        string(REGEX REPLACE "\\.(cpp|hpp)e$" ".\\1" _rel_cpp "${_rel}")
        set(_output "${_output_dir}/${_rel_cpp}")
        get_filename_component(_output_parent "${_output}" DIRECTORY)

        add_custom_command(
            OUTPUT "${_output}"
            COMMAND "${CMAKE_COMMAND}" -E make_directory "${_output_parent}"
            COMMAND ${CXXE_COMMAND} ${_include_args} translate "${_abs_source}" "${_output}"
            DEPENDS "${_abs_source}" ${CXXE_COMMAND} ${ARG_DEPENDS} ${_header_deps}
            COMMENT "CXXE ${_rel} -> ${_rel_cpp}"
            VERBATIM
        )

        set_source_files_properties("${_output}" PROPERTIES GENERATED TRUE)
        list(APPEND _generated "${_output}")
    endforeach()

    set(${OUT_VAR} "${_generated}" PARENT_SCOPE)
    set(${OUT_VAR}_INCLUDE_DIRS "${_generated_include_dirs}" PARENT_SCOPE)
endfunction()

function(cxxe_add_executable target)
    set(options WIN32 MACOSX_BUNDLE EXCLUDE_FROM_ALL)
    set(oneValueArgs OUTPUT_DIRECTORY)
    set(multiValueArgs SOURCES INCLUDE_DIRS DEPENDS)
    cmake_parse_arguments(PARSE_ARGV 1 ARG
        "${options}" "${oneValueArgs}" "${multiValueArgs}")

    if(ARG_UNPARSED_ARGUMENTS)
        list(APPEND ARG_SOURCES ${ARG_UNPARSED_ARGUMENTS})
    endif()
    if(NOT ARG_SOURCES)
        message(FATAL_ERROR "cxxe_add_executable(${target}): no source files")
    endif()

    _cxxe_find()
    if(ARG_OUTPUT_DIRECTORY)
        set(_out_dir "${ARG_OUTPUT_DIRECTORY}")
    else()
        set(_out_dir "${CMAKE_CURRENT_BINARY_DIR}/cxxe/${target}")
    endif()

    cxxe_transform_sources(_cxxe_sources
        SOURCES ${ARG_SOURCES}
        INCLUDE_DIRS ${ARG_INCLUDE_DIRS}
        DEPENDS ${ARG_DEPENDS}
        OUTPUT_DIRECTORY "${_out_dir}")

    set(_add_args)
    if(ARG_WIN32)
        list(APPEND _add_args WIN32)
    endif()
    if(ARG_MACOSX_BUNDLE)
        list(APPEND _add_args MACOSX_BUNDLE)
    endif()
    if(ARG_EXCLUDE_FROM_ALL)
        list(APPEND _add_args EXCLUDE_FROM_ALL)
    endif()
    add_executable("${target}" ${_add_args} ${_cxxe_sources})
    target_include_directories("${target}" BEFORE PRIVATE ${_cxxe_sources_INCLUDE_DIRS})
    target_include_directories("${target}" PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}"
        ${ARG_INCLUDE_DIRS}
        "${CXXE_STDE_DIR}"
    )

    # The CXXE runtime is always compiled directly into CXXE targets.
    cxxe_enable_runtime("${target}")
endfunction()

function(cxxe_add_library target)
    set(options STATIC SHARED MODULE EXCLUDE_FROM_ALL)
    set(oneValueArgs OUTPUT_DIRECTORY)
    set(multiValueArgs SOURCES INCLUDE_DIRS DEPENDS)
    cmake_parse_arguments(PARSE_ARGV 1 ARG
        "${options}" "${oneValueArgs}" "${multiValueArgs}")

    if(ARG_UNPARSED_ARGUMENTS)
        list(APPEND ARG_SOURCES ${ARG_UNPARSED_ARGUMENTS})
    endif()
    if(NOT ARG_SOURCES)
        message(FATAL_ERROR "cxxe_add_library(${target}): no source files")
    endif()

    _cxxe_find()
    set(_lib_type_count 0)
    if(ARG_STATIC)
        math(EXPR _lib_type_count "${_lib_type_count} + 1")
    endif()
    if(ARG_SHARED)
        math(EXPR _lib_type_count "${_lib_type_count} + 1")
    endif()
    if(ARG_MODULE)
        math(EXPR _lib_type_count "${_lib_type_count} + 1")
    endif()
    if(_lib_type_count GREATER 1)
        message(FATAL_ERROR
            "cxxe_add_library(${target}): STATIC, SHARED and MODULE are mutually exclusive")
    endif()

    if(ARG_OUTPUT_DIRECTORY)
        set(_out_dir "${ARG_OUTPUT_DIRECTORY}")
    else()
        set(_out_dir "${CMAKE_CURRENT_BINARY_DIR}/cxxe/${target}")
    endif()

    cxxe_transform_sources(_cxxe_sources
        SOURCES ${ARG_SOURCES}
        INCLUDE_DIRS ${ARG_INCLUDE_DIRS}
        DEPENDS ${ARG_DEPENDS}
        OUTPUT_DIRECTORY "${_out_dir}")

    set(_type_args)
    if(ARG_STATIC)
        list(APPEND _type_args STATIC)
    endif()
    if(ARG_SHARED)
        list(APPEND _type_args SHARED)
    endif()
    if(ARG_MODULE)
        list(APPEND _type_args MODULE)
    endif()
    if(ARG_EXCLUDE_FROM_ALL)
        list(APPEND _type_args EXCLUDE_FROM_ALL)
    endif()
    add_library("${target}" ${_type_args} ${_cxxe_sources})
    target_include_directories("${target}" BEFORE PRIVATE ${_cxxe_sources_INCLUDE_DIRS})
    target_include_directories("${target}" PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}"
        ${ARG_INCLUDE_DIRS}
        "${CXXE_STDE_DIR}"
    )

    # The CXXE runtime is always compiled directly into CXXE targets.
    cxxe_enable_runtime("${target}")
endfunction()
