/*
 * Cli/Main.c
 *
 * Entry point: parses the options and runs one command.
 */

#include "Core/Common.h"
#include "Cli/Cli.h"
#include "CodeGen/CodeGen.h"
#include "Core/FileIo.h"
#include "Core/Memory.h"
#include "Core/Path.h"
#include "Driver/Build.h"
#include "Driver/Migrate.h"
#include "Driver/Pipeline.h"
#include "Ir/Ir.h"
#include "Ir/IrDump.h"
#include "Ir/IrSerialize.h"
#include "Runtime/Runtime.h"

/* Writes a path the way Make reads it: spaces and special characters
   escaped. */
static void put_dependency(Str *out, const char *path) {
    for (; *path; ++path) {
        if (*path == ' ' || *path == '#') str_ch(out, '\\');
        if (*path == '$') str_ch(out, '$');
        str_ch(out, *path == '\\' ? '/' : *path);
    }
}

/* output: input header header... */
static void write_dependencies(const IR *ir, const char *output, const char *file) {
    Str out;
    size_t i;
    str_init(&out);
    put_dependency(&out, output);
    str_ch(&out, ':');
    for (i = 0; i < ir->included_n; ++i) {
        char *path = absolute_path0(ir->included[i]);
        str_put(&out, " \\\n  ");
        put_dependency(&out, path);
        free(path);
    }
    str_ch(&out, '\n');
    write_bytes(file, out.data, out.len);
    str_free(&out);
}

/* cxxe translate: `output` may be "-" for the standard output. */
static int run_translate(const char *input, const char *output, const BuildOptions *o) {
    IR ir;
    build_ir_from_cpp(&ir, input, o->include_dirs, o->include_dir_n);
    if (!strcmp(output, "-")) {
        Str out;
        emit_cpp_to_str(&ir, &out);
        fwrite(out.data ? out.data : "", 1, out.len, stdout);
        str_free(&out);
    } else {
        emit_exact(&ir, output);
        if (o->dependency_file) write_dependencies(&ir, output, o->dependency_file);
        printf("cxxe: %s -> %s\n", input, output);
    }
    ir_free(&ir);
    return 0;
}

/* cxxe check: goes through every stage, without writing anything. */
static int run_check(int argc, char **argv, const BuildOptions *o) {
    int i;
    for (i = 0; i < argc; ++i) {
        IR ir;
        Str out;
        build_ir_from_cpp(&ir, argv[i], o->include_dirs, o->include_dir_n);
        emit_cpp_to_str(&ir, &out); /* some errors are only found here */
        str_free(&out);
        ir_free(&ir);
    }
    return 0;
}

/* cxxe parse: saves the nodes, to inspect them with `cxxe dump`. */
static int run_parse(const char *input, const char *output, const BuildOptions *o) {
    IR ir;
    build_ir_from_cpp(&ir, input, o->include_dirs, o->include_dir_n);
    save_ir(&ir, output);
    printf("cxxe: %s -> %s (%zu nodes, %zu tokens)\n", input, output, ir.node_count, ir.tokens.n);
    ir_free(&ir);
    return 0;
}

/* cxxe emit (output given) and cxxe dump (output NULL): start from a .cpir
   file. */
static int run_ir_command(const char *input, const char *output) {
    IR ir;
    ir_init(&ir);
    load_ir(&ir, input);
    if (output) emit_exact(&ir, output); else dump_ir(&ir);
    ir_free(&ir);
    return 0;
}

/* Runs one command. argv holds its arguments, without its name. */
static int run_command(const char *command, int argc, char **argv, const BuildOptions *o) {
    if (!strcmp(command, "runtime")) return cxxe_runtime_command(argc + 1, argv - 1);
    if (!strcmp(command, "build")) return cxxe_build(argc, argv, o);
    if (!strcmp(command, "run")) return cxxe_run(argc, argv, o);
    if (!strcmp(command, "migrate")) return cxxe_migrate(argc, argv, o);
    if (argc && argv[0][0] == '-' && argv[0][1]) return invalid_option(argv[0]);
    if (!strcmp(command, "translate") || !strcmp(command, "roundtrip")) return argc == 2 ? run_translate(argv[0], argv[1], o) : command_usage(command);
    if (!strcmp(command, "check")) return argc ? run_check(argc, argv, o) : command_usage(command);
    if (!strcmp(command, "parse")) return argc == 2 ? run_parse(argv[0], argv[1], o) : command_usage(command);
    if (!strcmp(command, "emit")) return argc == 2 ? run_ir_command(argv[0], argv[1]) : command_usage(command);
    if (!strcmp(command, "dump")) return argc == 1 ? run_ir_command(argv[0], NULL) : command_usage(command);
    fprintf(stderr, "cxxe: error: unknown command '%s'\n", command);
    fprintf(stderr, "Try 'cxxe --help' for more information.\n");
    return 2;
}

/* The options come before the command; what follows belongs to it. */
int main(int argc, char **argv) {
    BuildOptions o;
    int i, result = -1;
    memset(&o, 0, sizeof(o));
    o.standard = "c++20";
    g_cxxe_executable_dir = cxxe_executable_dir0(argv[0]);

    for (i = 1; i < argc && argv[i][0] == '-' && result < 0; ++i) {
        const char *a = argv[i];
        if (!strcmp(a, "-h") || !strcmp(a, "--help")) { usage(stdout); result = 0; }
        else if (!strcmp(a, "-v") || !strcmp(a, "--version")) { print_version(); result = 0; }
        else if (!strncmp(a, "-std=", 5) && a[5]) o.standard = a + 5;
        else if (!strcmp(a, "-MF")) { if (i + 1 < argc) o.dependency_file = argv[++i]; else result = invalid_option(a); }
        else if (!strncmp(a, "-I", 2)) {
            const char *dir = a[2] ? a + 2 : i + 1 < argc ? argv[++i] : NULL;
            if (dir) build_options_add_include(&o, dir); else result = invalid_option("-I");
        } else result = invalid_option(a);
    }
    if (result < 0) {
        if (i >= argc) { usage(stderr); result = 2; }
        else result = run_command(argv[i], argc - i - 1, argv + i + 1, &o);
    }
    free((void *)o.include_dirs);
    free(g_cxxe_executable_dir);
    return result;
}
