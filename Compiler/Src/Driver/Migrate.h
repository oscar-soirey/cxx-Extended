/*
 * Driver/Migrate.h
 *
 * `cxxe migrate`: turns C++ files into C++Extended ones.
 */

#ifndef CXXE_DRIVER_MIGRATE_H
#define CXXE_DRIVER_MIGRATE_H

#include "Driver/Build.h"

/* migrate [--dry-run] <files or directories...>
   Renames each file (x.cpp -> x.cppe, x.hpp -> x.hppe, x.h -> x.he) after
   checking that cxxe gives it back unchanged, and updates the CMakeLists.txt
   files that name it. Returns 1 when some files could not be migrated. */
int cxxe_migrate(int argc, char **argv, const BuildOptions *o);

#endif /* CXXE_DRIVER_MIGRATE_H */
