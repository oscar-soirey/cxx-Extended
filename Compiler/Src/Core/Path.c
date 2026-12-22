/*
 * Core/Path.c
 *
 * Path manipulation and executable directory discovery.
 */

#include "Core/Common.h"
#include "Core/Path.h"
#include "Core/Memory.h"
#include "Core/StrBuf.h"

#ifdef _WIN32
#include <direct.h>
#include <windows.h>
#define GET_CWD(buffer, size) _getcwd((buffer), (int)(size))
#else
#define GET_CWD(buffer, size) getcwd((buffer), (size))
#include <limits.h>
#include <unistd.h>
#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif
#endif

char *g_cxxe_executable_dir = NULL;

/* Asks the system, since argv[0] is only a name when cxxe is found in the
   PATH. The standard headers are in stde/ in this directory. */
char *cxxe_executable_dir0(const char *argv0) {
    char buf[32768];
#ifdef _WIN32
    {
        DWORD len = GetModuleFileNameA(NULL, buf, (DWORD)sizeof(buf));
        if (len > 0 && len < sizeof(buf)) {
            buf[len] = 0;
            {
                char *dir = path_dirname0(buf);
                char *norm = normalize_path0(dir);
                free(dir);
                return norm;
            }
        }
    }
#else
    {
#ifdef __APPLE__
        char found[8192];
        uint32_t size = sizeof(found);
        /* follow a symbolic link such as /usr/local/bin/cxxe */
        ssize_t len = _NSGetExecutablePath(found, &size) == 0 && realpath(found, buf) ? (ssize_t)strlen(buf) : -1;
#else
        ssize_t len = readlink("/proc/self/exe", buf, sizeof(buf) - 1);
#endif
        if (len > 0) {
            buf[len] = 0;
            {
                char *dir = path_dirname0(buf);
                char *norm = normalize_path0(dir);
                free(dir);
                return norm;
            }
        }
    }
#endif

    /* Fallback for platforms without a reliable executable-path API. */
    if (argv0 && *argv0) {
        int has_sep = strchr(argv0, '/') != NULL || strchr(argv0, '\\') != NULL;
        if (has_sep) {
            char *dir = path_dirname0(argv0);
            char *norm = normalize_path0(dir);
            free(dir);
            return norm;
        }
    }

    return xstrdup0(".");
}

/* "a/b.c" -> "a", "b.c" -> ".", "/b" -> "/" */
char *path_dirname0(const char *path) {
    const char *a = strrchr(path, '/');
    const char *b = strrchr(path, '\\');
    const char *p = a ? (b ? (a > b ? a : b) : a) : b;
    if (!p) return xstrdup0(".");
    if (p == path) return xstrndup0(path, 1);
    return xstrndup0(path, (size_t)(p - path));
}

char *path_join0(const char *dir, const char *name) {
    size_t a = strlen(dir), b = strlen(name);
    Str s; str_init(&s);
    str_putn(&s, dir, a);
    if (a && dir[a - 1] != '/' && dir[a - 1] != '\\') str_ch(&s, '/');
    str_putn(&s, name, b);
    return str_take(&s);
}

/* Removes `.` and `..` and uses `/`, without looking at the disk. The same
   file then always has the same name. */
char *normalize_path0(const char *path) {
    Str out; size_t i = 0, n = strlen(path); int absolute = 0, drive;
    char **parts = NULL; size_t pn = 0, pc = 0;
    char *tmp = xstrdup0(path), *p = tmp;
    str_init(&out);
    for (i = 0; i < n; ++i) if (tmp[i] == '\\') tmp[i] = '/';
    drive = isalpha((unsigned char)tmp[0]) && tmp[1] == ':';
    if (drive) { str_ch(&out, tmp[0]); str_ch(&out, ':'); p += 2; }
    if (*p == '/') {
        absolute = 1;
#ifdef _WIN32
        if (!drive && p[1] == '/') str_ch(&out, '/'); /* //server/share */
#endif
        str_ch(&out, '/');
    }
    while (*p) {
        char *start;
        while (*p == '/') p++;
        if (!*p) break;
        start = p;
        while (*p && *p != '/') p++;
        if (*p) *p++ = 0;
        if (strcmp(start, ".") == 0) continue;
        if (strcmp(start, "..") == 0) {
            if (pn && strcmp(parts[pn - 1], "..") != 0) { free(parts[--pn]); }
            else if (!absolute) {
                if (pn == pc) { pc = pc ? pc * 2 : 8; parts = (char **)xrealloc(parts, pc * sizeof(*parts)); }
                parts[pn++] = xstrdup0("..");
            }
            continue;
        }
        if (pn == pc) { pc = pc ? pc * 2 : 8; parts = (char **)xrealloc(parts, pc * sizeof(*parts)); }
        parts[pn++] = xstrdup0(start);
    }
    for (i = 0; i < pn; ++i) {
        if (i) str_ch(&out, '/');
        str_put(&out, parts[i]);
        free(parts[i]);
    }
    free(parts); free(tmp);
    if (out.len == 0) str_put(&out, ".");
    return str_take(&out);
}

/* Same, from the current directory. */
char *absolute_path0(const char *path) {
    char cwd[4096];
    char *joined, *result;
    if (path[0] == '/' || path[0] == '\\' || (isalpha((unsigned char)path[0]) && path[1] == ':') || !GET_CWD(cwd, sizeof(cwd))) return normalize_path0(path);
    joined = path_join0(cwd, path);
    result = normalize_path0(joined);
    free(joined);
    return result;
}

int file_exists0(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    fclose(f);
    return 1;
}

char *generated_name0(const char *path) {
    static const char *const extensions[] = { ".cppe", ".hppe", ".he", NULL };
    const char *dot = strrchr(path, '.');
    size_t i;
    for (i = 0; dot && extensions[i]; ++i) if (!strcmp(dot, extensions[i])) return xstrndup0(path, strlen(path) - 1);
    return NULL;
}
