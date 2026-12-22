/*
 * Cli/Cli.c
 *
 * Command line help and usage errors.
 */

#include "Core/Common.h"
#include "Cli/Cli.h"

void print_version(void) {
    printf("CXXE " CXXE_VERSION "\n");
}

void usage(FILE *stream) {
    fputs(
        "CXXE " CXXE_VERSION " - C++Extended to C++ translator\n"
        "\n"
        "Usage:\n"
        "  cxxe [options] <command> [arguments]\n"
        "\n"
        "Translation:\n"
        "  translate <input.cppe> <output.cpp>  Generate C++ from C++Extended ('-' writes to stdout)\n"
        "  check <input.cppe>...                Report errors without writing anything\n"
        "\n"
        "Programs (needs a C++ compiler: $CXX, g++ or clang++):\n"
        "  build <sources...> [-o program]      Translate, compile and link\n"
        "  run <source.cppe> [arguments...]     Build in a temporary directory, then run\n"
        "\n"
        "Existing C++ projects:\n"
        "  migrate [--dry-run] [--headers] <files or directories...>\n"
        "                                       Rename C++ files so that they can use C++Extended\n"
        "\n"
        "Runtime:\n"
        "  runtime export <directory>           Write cxxe_runtime.hpp and cxxe_runtime.cpp\n"
        "  runtime header <output.hpp|->        Write only the header\n"
        "  runtime source <output.cpp|->        Write only the source\n"
        "\n"
        "Compiler development:\n"
        "  parse <input.cppe> <output.cpir>     Save the intermediate representation\n"
        "  emit <input.cpir> <output.cpp>       Generate C++ from it\n"
        "  dump <input.cpir>                    Print it\n"
        "  roundtrip <input> <output>           Former name of translate\n"
        "\n"
        "Options:\n"
        "  -I <dir>                             Add an include directory (repeatable)\n"
        "  -MF <file>                           Make rule with the headers used by translate\n"
        "  -std=<standard>                      C++ standard for build and run (default c++20)\n"
        "  -h, --help                           Show this help\n"
        "  -v, --version                        Show the version\n"
        "\n"
        "Arguments of build after '--' are passed to the C++ compiler.\n",
        stream);
}

int invalid_option(const char *arg) {
    fprintf(stderr, "cxxe: error: invalid option '%s'\n", arg);
    fprintf(stderr, "Try 'cxxe --help' for more information.\n");
    return 2;
}

int command_usage(const char *command) {
    fprintf(stderr, "cxxe: error: invalid arguments for command '%s'\n", command);
    fprintf(stderr, "Try 'cxxe --help' for more information.\n");
    return 2;
}
