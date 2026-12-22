/*
 * Core/FileIo.h
 *
 * Whole-file read/write and directory creation.
 */

#ifndef CXXE_CORE_FILE_IO_H
#define CXXE_CORE_FILE_IO_H

#include "Core/Common.h"

uint8_t *read_bytes(const char *path, size_t *size_out);
void write_bytes(const char *path, const void *data, size_t n);
/* mkdir -p. Returns 0 on failure (errno is set). */
int make_directories(const char *path);

/* Calls f with each file under `dir`, in alphabetical order. Hidden and build
   directories are skipped. Returns 0 when `dir` is not a directory. */
int list_files(const char *dir, void (*f)(void *ctx, const char *path), void *ctx);

#endif /* CXXE_CORE_FILE_IO_H */
