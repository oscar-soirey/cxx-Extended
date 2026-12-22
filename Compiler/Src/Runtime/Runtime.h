/*
 * Runtime/Runtime.h
 *
 * Embedded CXXE runtime sources and runtime export command.
 */

#ifndef CXXE_RUNTIME_RUNTIME_H
#define CXXE_RUNTIME_RUNTIME_H

#include "Core/Common.h"

/* Lines of the embedded files, NULL-terminated. */
extern const char *const CXXE_RUNTIME_HPP_LINES[];
extern const char *const CXXE_RUNTIME_CPP_LINES[];
/* `cxxe runtime ...`; argv[0] is "runtime". Returns the exit code. */
int cxxe_runtime_command(int argc, char **argv);
/* Writes cxxe_runtime.hpp and .cpp into directory (created if needed). */
int cxxe_runtime_export(const char *directory);

#endif /* CXXE_RUNTIME_RUNTIME_H */
