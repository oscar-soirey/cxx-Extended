/*
 * Cli/Cli.h
 *
 * Command line help and usage errors.
 */

#ifndef CXXE_CLI_CLI_H
#define CXXE_CLI_CLI_H

#include "Core/Common.h"

#define CXXE_VERSION "0.3.0"

void print_version(void);
void usage(FILE *stream);
/* Print an error and return the exit code of a usage error (2). */
int invalid_option(const char *arg);
int command_usage(const char *command);

#endif /* CXXE_CLI_CLI_H */
