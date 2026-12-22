/*
 * Runtime/RuntimeExport.c
 *
 * `cxxe runtime ...` command: export the embedded runtime to disk.
 */

#include "Core/Common.h"
#include "Runtime/Runtime.h"
#include "Cli/Cli.h"
#include "Core/FileIo.h"
#include "Core/Memory.h"

/* The runtime is stored as an array of lines: some compilers limit the
   length of a string literal. */
static int write_lines(const char *path, const char *const *lines) {
    FILE *f = fopen(path, "wb");
    if (!f) {
        fprintf(stderr, "cxxe: error: cannot create '%s': %s\n", path, strerror(errno));
        return 0;
    }
    for (; *lines; ++lines) {
        if (fputs(*lines, f) < 0) {
            fclose(f);
            fprintf(stderr, "cxxe: error: cannot write '%s'\n", path);
            return 0;
        }
    }
    if (fclose(f) != 0) {
        fprintf(stderr, "cxxe: error: cannot close '%s'\n", path);
        return 0;
    }
    return 1;
}

static int cxxe_runtime_emit_one(const char *kind, const char *output) {
    const char *const *lines = strcmp(kind, "header") == 0 ? CXXE_RUNTIME_HPP_LINES : CXXE_RUNTIME_CPP_LINES;
    if (strcmp(output, "-") == 0) {
        for (; *lines; ++lines) if (fputs(*lines, stdout) < 0) return 0;
        return 1;
    }
    return write_lines(output, lines);
}

/* Writes cxxe_runtime.hpp and cxxe_runtime.cpp in the directory, which is
   created if needed. */
int cxxe_runtime_export(const char *directory) {
    char *hpp, *cpp;
    size_t n;
    if (!directory || !*directory) return 0;
    if (!make_directories(directory)) {
        fprintf(stderr, "cxxe: error: cannot create runtime directory '%s': %s\n", directory, strerror(errno));
        return 0;
    }
    n = strlen(directory);
    hpp = (char *)xmalloc(n + strlen("/cxxe_runtime.hpp") + 1);
    cpp = (char *)xmalloc(n + strlen("/cxxe_runtime.cpp") + 1);
    snprintf(hpp, n + strlen("/cxxe_runtime.hpp") + 1, "%s/cxxe_runtime.hpp", directory);
    snprintf(cpp, n + strlen("/cxxe_runtime.cpp") + 1, "%s/cxxe_runtime.cpp", directory);
    if (!cxxe_runtime_emit_one("header", hpp) || !cxxe_runtime_emit_one("source", cpp)) {
        free(hpp); free(cpp);
        return 0;
    }
    free(hpp);
    free(cpp);
    return 1;
}

/* cxxe runtime export|header|source */
int cxxe_runtime_command(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr, "cxxe: error: runtime expects 'export', 'header', or 'source'\n");
        return 2;
    }
    if (strcmp(argv[1], "--help") == 0 || strcmp(argv[1], "-h") == 0) {
        printf(
            "Usage: cxxe runtime <command> <output>\n"
            "\n"
            "Commands:\n"
            "  export <directory>    Write cxxe_runtime.hpp and cxxe_runtime.cpp\n"
            "  header <output.hpp|->  Write only cxxe_runtime.hpp\n"
            "  source <output.cpp|->  Write only cxxe_runtime.cpp\n"
            "\n"
            "Use '-' as the output path to write the requested artifact to stdout.\n");
        return 0;
    }
    if (strcmp(argv[1], "export") == 0) {
        if (argc != 3 || !*argv[2]) return command_usage("runtime export");
        return cxxe_runtime_export(argv[2]) ? 0 : 1;
    }
    if (strcmp(argv[1], "header") == 0) {
        if (argc != 3 || !*argv[2]) return command_usage("runtime header");
        return cxxe_runtime_emit_one("header", argv[2]) ? 0 : 1;
    }
    if (strcmp(argv[1], "source") == 0) {
        if (argc != 3 || !*argv[2]) return command_usage("runtime source");
        return cxxe_runtime_emit_one("source", argv[2]) ? 0 : 1;
    }
    fprintf(stderr, "cxxe: error: unknown runtime command '%s'\n", argv[1]);
    fprintf(stderr, "Try 'cxxe --help' for more information.\n");
    return 2;
}
