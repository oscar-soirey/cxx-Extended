/*
 * Core/FileIo.c
 *
 * Whole-file read/write and directory creation.
 */

#include "Core/Common.h"
#include "Core/FileIo.h"
#include "Core/Memory.h"
#include "Core/Path.h"

#ifdef _WIN32
#include <direct.h>
#include <windows.h>
#define MAKE_DIR(path) _mkdir(path)
#else
#include <dirent.h>
#include <sys/stat.h>
#define MAKE_DIR(path) mkdir((path), 0777)
#endif

/* The content is followed by a zero that is not counted, so that it can be
   used as a string. */
uint8_t *read_bytes(const char *path, size_t *size_out) {
    FILE *f = fopen(path, "rb");
    long end;
    size_t n, got;
    uint8_t *p;
    if (!f) die("cannot open '%s': %s", path, strerror(errno));
    if (fseek(f, 0, SEEK_END) != 0) die("cannot seek '%s'", path);
    end = ftell(f);
    if (end < 0) die("cannot size '%s'", path);
    if (fseek(f, 0, SEEK_SET) != 0) die("cannot rewind '%s'", path);
    n = (size_t)end;
    p = (uint8_t *)xmalloc(n + 1);
    got = fread(p, 1, n, f);
    fclose(f);
    if (got != n) die("cannot read '%s'", path);
    p[n] = 0;
    if (size_out) *size_out = n;
    return p;
}

void write_bytes(const char *path, const void *data, size_t n) {
    FILE *f = fopen(path, "wb");
    if (!f) die("cannot create '%s': %s", path, strerror(errno));
    if (n && fwrite(data, 1, n, f) != n) {
        fclose(f);
        die("cannot write '%s'", path);
    }
    if (fclose(f) != 0) die("cannot close '%s'", path);
}

/* Creates each parent in turn: a/, a/b/, a/b/c. */
int make_directories(const char *path) {
    char *tmp = xstrdup0(path), *p;
    int ok = *path != 0;
    for (p = tmp; ok && *p; ++p) {
        char c = *p;
        if ((c != '/' && c != '\\') || p == tmp || p[-1] == ':') continue;
        *p = 0;
        ok = MAKE_DIR(tmp) == 0 || errno == EEXIST;
        *p = c;
    }
    ok = ok && (MAKE_DIR(tmp) == 0 || errno == EEXIST);
    free(tmp);
    return ok;
}

static int is_skipped_directory(const char *name) {
    static const char *const skipped[] = { "build", "out", "node_modules", NULL };
    size_t i;
    if (name[0] == '.' || !strncmp(name, "cmake-build", 11) || !strncmp(name, "build-", 6)) return 1;
    for (i = 0; skipped[i]; ++i) if (!strcmp(name, skipped[i])) return 1;
    return 0;
}

static int compare_names(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

int list_files(const char *dir, void (*f)(void *ctx, const char *path), void *ctx) {
    char **names = NULL;
    size_t n = 0, i;
#ifdef _WIN32
    char *pattern = path_join0(dir, "*");
    WIN32_FIND_DATAA found;
    HANDLE h = FindFirstFileA(pattern, &found);
    free(pattern);
    if (h == INVALID_HANDLE_VALUE) return 0;
    do {
        names = (char **)xrealloc(names, (n + 1) * sizeof(*names));
        names[n++] = xstrdup0(found.cFileName);
    } while (FindNextFileA(h, &found));
    FindClose(h);
#else
    struct dirent *entry;
    DIR *d = opendir(dir);
    if (!d) return 0;
    while ((entry = readdir(d)) != NULL) {
        names = (char **)xrealloc(names, (n + 1) * sizeof(*names));
        names[n++] = xstrdup0(entry->d_name);
    }
    closedir(d);
#endif
    if (n) qsort(names, n, sizeof(*names), compare_names);
    for (i = 0; i < n; ++i) {
        char *path = path_join0(dir, names[i]);
        if (!is_skipped_directory(names[i]) && !list_files(path, f, ctx)) f(ctx, path);
        free(path);
        free(names[i]);
    }
    free(names);
    return 1;
}
