/*
 * Frontend/IncludeResolver.h
 *
 * Include resolution and import of the declarations found in included headers.
 */

#ifndef CXXE_FRONTEND_INCLUDE_RESOLVER_H
#define CXXE_FRONTEND_INCLUDE_RESOLVER_H

#include "Core/Common.h"
#include "Ir/Ir.h"

typedef struct {
    char **visited;
    size_t visited_n, visited_cap;
    char **include_dirs;
    size_t include_dir_n, include_dir_cap;
} IncludeContext;

size_t import_included_declarations(IR *dst, const IR *scan, const char *main_path,
                                    const char *const *include_dirs, size_t include_dir_n);
char *cxxe_resolve_include(const char *current_file, const char *directive,
                           const char *const *include_dirs, size_t include_dir_n);
/* Copies the declarations of src (not their code) into dst as external nodes. */
void import_declarations(IR *dst, const IR *src);

#endif /* CXXE_FRONTEND_INCLUDE_RESOLVER_H */
