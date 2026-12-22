/*
 * Driver/Build.h
 *
 * `cxxe build` and `cxxe run`: translation followed by a call to the C++
 * compiler of the machine. Projects should prefer CMake/CXXE.cmake.
 */

#ifndef CXXE_DRIVER_BUILD_H
#define CXXE_DRIVER_BUILD_H

#include "Core/Common.h"

typedef struct {
    const char **include_dirs;
    size_t include_dir_n;
    const char *standard;
    const char *dependency_file; /* -MF: written by translate, NULL when not asked for */
} BuildOptions;

void build_options_add_include(BuildOptions *o, const char *dir);
/* build <sources...> [-o program] [-I dir] [-- compiler arguments...] */
int cxxe_build(int argc, char **argv, const BuildOptions *o);
/* run <source> [program arguments...]; returns the program's exit code. */
int cxxe_run(int argc, char **argv, const BuildOptions *o);

#endif /* CXXE_DRIVER_BUILD_H */
