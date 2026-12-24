# CXXE.cmake
#
# CMake integration of cxxe, the C++Extended to C++ translator.
#
# In an existing project, one line makes a target accept .cppe, .hppe and .he
# files next to its C++ ones:
#
#   add_executable(app src/main.cppe src/util.cpp)
#   cxxe_enable(app)
#
# Shortcuts that create the target too:
#
#   cxxe_add_executable(target [WIN32] [MACOSX_BUNDLE] [EXCLUDE_FROM_ALL]
#                       [INCLUDE_DIRS ...] sources...)
#   cxxe_add_library(target [STATIC|SHARED|MODULE|OBJECT] [EXCLUDE_FROM_ALL]
#                    [INCLUDE_DIRS ...] sources...)
#
# The translation happens during the build, when a file or a header it includes
# has changed. It is set up at the end of the directory, so sources and include
# directories can still be added after cxxe_enable.
#
# x.cppe gives x.cpp, x.hppe gives x.hpp and x.he gives x.h, written under
# cxxe-generated/<target> in the build directory. The headers translated are
# those of the target's sources, next to them, and in its include directories.
# They are included by their C++Extended name or by their C++ one: files that
# include "x.hpp" need no change when it becomes x.hppe. Targets that link to a
# library find its generated headers.
#
# The compiler is, in this order:
#   - the `cxxe` target, when Compiler/ is part of the build (add_subdirectory
#     or FetchContent);
#   - CXXE_EXECUTABLE, a path to cxxe;
#   - cxxe found next to this module's parent directory, or on PATH.

include_guard(GLOBAL)

if(CMAKE_VERSION VERSION_LESS 3.21)
    message(FATAL_ERROR "CXXE.cmake needs CMake 3.21 or later")
endif()

set(_CXXE_MODULE_DIR "${CMAKE_CURRENT_LIST_DIR}")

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
    set(_dir "${CMAKE_CURRENT_BINARY_DIR}/cxxe-generated/runtime")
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

# Adds the runtime to a target. Done by cxxe_enable.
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
    # <gpu> opens the driver of the graphics card when the program runs.
    target_link_libraries("${target}" PRIVATE ${CMAKE_DL_LIBS})
endfunction()

# Place of a file in the generated tree. The layout of the sources is kept, so
# that relative includes work.
function(_cxxe_generated_path out_var root path)
    cmake_path(IS_PREFIX CMAKE_CURRENT_SOURCE_DIR "${path}" NORMALIZE _is_local)
    cmake_path(IS_PREFIX CMAKE_SOURCE_DIR "${path}" NORMALIZE _is_project)
    if(_is_local)
        cmake_path(RELATIVE_PATH path BASE_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}" OUTPUT_VARIABLE _relative)
    elseif(_is_project)
        cmake_path(RELATIVE_PATH path BASE_DIRECTORY "${CMAKE_SOURCE_DIR}" OUTPUT_VARIABLE _relative)
        set(_relative "_project/${_relative}")
    else()
        string(REPLACE ":" "" _relative "_outside/${path}")
    endif()
    set(_result "${root}/${_relative}")
    cmake_path(NORMAL_PATH _result)
    set(${out_var} "${_result}" PARENT_SCOPE)
endfunction()

# Include directories of a property that exist now, without the ones that
# depend on the configuration.
function(_cxxe_plain_directories out_var)
    set(_result)
    foreach(_dir IN LISTS ARGN)
        string(REGEX REPLACE "^\\$<BUILD_INTERFACE:(.*)>$" "\\1" _dir "${_dir}")
        if(NOT _dir MATCHES "\\$<" AND NOT _dir MATCHES "/cxxe-generated/" AND IS_DIRECTORY "${_dir}")
            cmake_path(SET _dir NORMALIZE "${_dir}")
            list(APPEND _result "${_dir}")
        endif()
    endforeach()
    list(REMOVE_DUPLICATES _result)
    set(${out_var} "${_result}" PARENT_SCOPE)
endfunction()

# Directories searched for `#include "x"` only. Unlike -I, a file called
# string.h there does not hide <string.h>. Visual C++ has no such option.
function(_cxxe_quote_directories target scope)
    foreach(_dir IN LISTS ARGN)
        if(MSVC)
            target_include_directories("${target}" ${scope} "$<BUILD_INTERFACE:${_dir}>")
        else()
            target_compile_options("${target}" ${scope} "$<BUILD_INTERFACE:$<$<COMPILE_LANGUAGE:CXX>:-iquote${_dir}>>")
        endif()
    endforeach()
endfunction()

# Runs at the end of the directory that called cxxe_enable.
function(_cxxe_process target)
    _cxxe_find()
    get_target_property(_type "${target}" TYPE)
    get_target_property(_sources "${target}" SOURCES)
    get_target_property(_includes "${target}" INCLUDE_DIRECTORIES)
    get_target_property(_interface "${target}" INTERFACE_INCLUDE_DIRECTORIES)
    foreach(_list _sources _includes _interface)
        if(NOT ${_list})
            set(${_list})
        endif()
    endforeach()
    _cxxe_plain_directories(_includes ${_includes})
    _cxxe_plain_directories(_interface ${_interface})
    set(_root "${CMAKE_CURRENT_BINARY_DIR}/cxxe-generated/${target}")

    # Files to translate, and directories of the sources.
    set(_inputs)
    set(_kept)
    set(_source_dirs)
    foreach(_source IN LISTS _sources)
        if(_source MATCHES "\\$<")
            list(APPEND _kept "${_source}")
            continue()
        endif()
        cmake_path(ABSOLUTE_PATH _source BASE_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}" NORMALIZE OUTPUT_VARIABLE _absolute)
        if(NOT EXISTS "${_absolute}" AND _source MATCHES "\\.(cpp|hpp|h)$" AND EXISTS "${_absolute}e")
            string(APPEND _source "e") # migrated: the target still names x.cpp
            string(APPEND _absolute "e")
        endif()
        if(_source MATCHES "\\.(cppe|hppe|he)$")
            if(NOT EXISTS "${_absolute}")
                message(FATAL_ERROR "Source of the target '${target}' not found: ${_absolute}")
            endif()
            list(APPEND _inputs "${_absolute}")
        else()
            list(APPEND _kept "${_source}")
        endif()
        cmake_path(GET _absolute PARENT_PATH _dir)
        list(APPEND _source_dirs "${_dir}")
    endforeach()
    list(REMOVE_DUPLICATES _source_dirs)
    foreach(_dir IN LISTS _source_dirs)
        file(GLOB _headers CONFIGURE_DEPENDS "${_dir}/*.hppe" "${_dir}/*.he")
        list(APPEND _inputs ${_headers})
    endforeach()
    foreach(_dir IN LISTS _includes _interface)
        file(GLOB_RECURSE _headers CONFIGURE_DEPENDS "${_dir}/*.hppe" "${_dir}/*.he")
        list(APPEND _inputs ${_headers})
    endforeach()
    list(REMOVE_DUPLICATES _inputs)
    if(NOT CMAKE_BINARY_DIR STREQUAL CMAKE_SOURCE_DIR)
        string(REGEX REPLACE "([][+.*()^$?|\\\\])" "\\\\\\1" _build_regex "${CMAKE_BINARY_DIR}")
        list(FILTER _inputs EXCLUDE REGEX "^${_build_regex}/")
    endif()

    # cxxe reads the original headers, not the generated ones.
    if(_type STREQUAL "INTERFACE_LIBRARY")
        set(_all "$<TARGET_PROPERTY:${target},INTERFACE_INCLUDE_DIRECTORIES>")
    else()
        set(_all "$<TARGET_PROPERTY:${target},INCLUDE_DIRECTORIES>")
    endif()
    set(_original "$<FILTER:${_all},EXCLUDE,/cxxe-generated/>")

    set(_generated)
    foreach(_input IN LISTS _inputs)
        string(REGEX REPLACE "e$" "" _name "${_input}")
        _cxxe_generated_path(_output "${_root}" "${_name}")
        cmake_path(GET _output PARENT_PATH _output_dir)
        file(MAKE_DIRECTORY "${_output_dir}")
        cmake_path(RELATIVE_PATH _input BASE_DIRECTORY "${CMAKE_SOURCE_DIR}" OUTPUT_VARIABLE _shown)
        add_custom_command(
            OUTPUT "${_output}"
            COMMAND ${CXXE_COMMAND} "$<$<BOOL:${_original}>:-I$<JOIN:${_original},;-I>>" -MF "${_output}.d" translate "${_input}" "${_output}"
            DEPENDS "${_input}" ${CXXE_COMMAND}
            DEPFILE "${_output}.d"
            COMMENT "CXXE ${_shown}"
            COMMAND_EXPAND_LISTS
            VERBATIM
        )
        set_source_files_properties("${_output}" PROPERTIES GENERATED TRUE)
        list(APPEND _generated "${_output}")
    endforeach()

    # Generated directories come first.
    set(_generated_dirs)
    foreach(_dir IN LISTS _includes)
        _cxxe_generated_path(_mapped "${_root}" "${_dir}")
        list(APPEND _generated_dirs "${_mapped}")
    endforeach()

    # `#include "y.h"` is searched next to the file that contains it. That file
    # may have been generated while y.h was not, or the opposite: look in both
    # directories.
    set(_neighbours)
    set(_public_neighbours)
    foreach(_input IN LISTS _inputs)
        cmake_path(GET _input PARENT_PATH _dir)
        list(APPEND _source_dirs "${_dir}")
        foreach(_public IN LISTS _interface)
            cmake_path(IS_PREFIX _public "${_dir}" _is_public)
            if(_is_public)
                _cxxe_generated_path(_mapped "${_root}" "${_dir}")
                list(APPEND _public_neighbours "${_mapped}" "${_dir}")
            endif()
        endforeach()
    endforeach()
    foreach(_dir IN LISTS _source_dirs)
        _cxxe_generated_path(_mapped "${_root}" "${_dir}")
        list(APPEND _neighbours "${_mapped}" "${_dir}")
    endforeach()
    list(REMOVE_DUPLICATES _neighbours)
    list(REMOVE_DUPLICATES _public_neighbours)
    set(_generated_interface)
    foreach(_dir IN LISTS _interface)
        _cxxe_generated_path(_mapped "${_root}" "${_dir}")
        list(APPEND _generated_interface "$<BUILD_INTERFACE:${_mapped}>")
    endforeach()

    # The generated headers may include the runtime and the standard headers.
    _cxxe_prepare_runtime(_runtime_dir)
    if(_generated_interface)
        target_include_directories("${target}" INTERFACE "$<BUILD_INTERFACE:${_runtime_dir}>" "$<BUILD_INTERFACE:${CXXE_STDE_DIR}>")
        target_include_directories("${target}" BEFORE INTERFACE ${_generated_interface})
        _cxxe_quote_directories("${target}" INTERFACE ${_public_neighbours})
    endif()

    if(_type STREQUAL "INTERFACE_LIBRARY") # header-only: nothing is compiled
        add_custom_target("${target}_cxxe" DEPENDS ${_generated} "${_runtime_dir}/cxxe_runtime.hpp")
        add_dependencies("${target}" "${target}_cxxe")
        return()
    endif()
    set_target_properties("${target}" PROPERTIES SOURCES "${_kept};${_generated}")
    target_include_directories("${target}" BEFORE PRIVATE ${_generated_dirs})
    target_include_directories("${target}" PRIVATE "${CXXE_STDE_DIR}")
    _cxxe_quote_directories("${target}" PRIVATE ${_neighbours})
    cxxe_enable_runtime("${target}")
endfunction()

function(cxxe_enable target)
    if(NOT TARGET "${target}")
        message(FATAL_ERROR "cxxe_enable: there is no target '${target}'")
    endif()
    get_target_property(_directory "${target}" SOURCE_DIR)
    if(NOT _directory STREQUAL CMAKE_CURRENT_SOURCE_DIR)
        message(FATAL_ERROR "cxxe_enable(${target}) must be called in the directory that creates the target: ${_directory}")
    endif()
    get_target_property(_enabled "${target}" CXXE_ENABLED)
    if(_enabled)
        return()
    endif()
    _cxxe_find() # report a missing compiler here
    set_target_properties("${target}" PROPERTIES CXXE_ENABLED TRUE)
    cmake_language(EVAL CODE "cmake_language(DEFER CALL _cxxe_process [[${target}]])")
endfunction()

function(cxxe_add_executable target)
    cmake_parse_arguments(PARSE_ARGV 1 ARG "WIN32;MACOSX_BUNDLE;EXCLUDE_FROM_ALL" "" "SOURCES;INCLUDE_DIRS")
    set(_options)
    foreach(_option WIN32 MACOSX_BUNDLE EXCLUDE_FROM_ALL)
        if(ARG_${_option})
            list(APPEND _options ${_option})
        endif()
    endforeach()
    add_executable("${target}" ${_options} ${ARG_SOURCES} ${ARG_UNPARSED_ARGUMENTS})
    target_include_directories("${target}" PRIVATE ${ARG_INCLUDE_DIRS})
    cxxe_enable("${target}")
endfunction()

function(cxxe_add_library target)
    cmake_parse_arguments(PARSE_ARGV 1 ARG "STATIC;SHARED;MODULE;OBJECT;EXCLUDE_FROM_ALL" "" "SOURCES;INCLUDE_DIRS")
    set(_options)
    foreach(_option STATIC SHARED MODULE OBJECT EXCLUDE_FROM_ALL)
        if(ARG_${_option})
            list(APPEND _options ${_option})
        endif()
    endforeach()
    add_library("${target}" ${_options} ${ARG_SOURCES} ${ARG_UNPARSED_ARGUMENTS})
    target_include_directories("${target}" PRIVATE ${ARG_INCLUDE_DIRS})
    cxxe_enable("${target}")
endfunction()
