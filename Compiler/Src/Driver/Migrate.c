/*
 * Driver/Migrate.c
 *
 * `cxxe migrate` (see Migrate.h).
 */

#include "Core/Common.h"
#include "Driver/Migrate.h"
#include "Cli/Cli.h"
#include "CodeGen/CodeGen.h"
#include "Core/FileIo.h"
#include "Core/Memory.h"
#include "Core/Path.h"
#include "Core/StrBuf.h"
#include "Driver/Pipeline.h"

typedef struct {
    const BuildOptions *options;
    int dry_run, headers;
    size_t migrated, refused;
} Migration;

/* ------------------------------------------------------------------------- */
/* Verification                                                               */
/* ------------------------------------------------------------------------- */

typedef struct { char message[600]; unsigned line; } FirstError;

/* Diagnostic hook: keeps the message instead of printing it. */
static void remember_error(void *ctx, int severity, const char *path, unsigned line, unsigned column, const char *message) {
    FirstError *e = (FirstError *)ctx;
    (void)path;
    (void)column;
    if (severity != CXXE_DIAG_ERROR) return; /* missing includes do not matter here */
    e->line = line;
    snprintf(e->message, sizeof(e->message), "%s", message);
}

/* Does cxxe give the file back byte for byte? Otherwise explains why. */
static int is_unchanged(const char *path, const BuildOptions *o, FirstError *e) {
    jmp_buf jump;
    volatile int ok = 0;
    memset(e, 0, sizeof(*e));
    g_cxxe_diag_hook = remember_error;
    g_cxxe_diag_ctx = e;
    g_cxxe_fatal_jmp = &jump;
    if (setjmp(jump) == 0) {
        IR ir;
        Str out;
        size_t i;
        build_ir_from_cpp(&ir, path, o->include_dirs, o->include_dir_n);
        emit_cpp_to_str(&ir, &out);
        ok = out.len == ir.source_size && !memcmp(out.data ? out.data : "", ir.source, out.len);
        if (!ok) { /* the first difference, after the lines cxxe adds at the top */
            size_t start = 0;
            if (out.data && !strncmp(out.data, "#line", 5)) while (out.data[start] && out.data[start++] != '\n') {}
            e->line = 1;
            for (i = 0; i < ir.source_size && start + i < out.len && out.data[start + i] == (char)ir.source[i]; ++i) if (ir.source[i] == '\n') e->line++;
            snprintf(e->message, sizeof(e->message), "this line has another meaning in C++Extended");
        }
        str_free(&out);
        ir_free(&ir);
    }
    g_cxxe_fatal_jmp = NULL;
    g_cxxe_diag_hook = NULL;
    g_cxxe_diag_ctx = NULL;
    return ok;
}

/* ------------------------------------------------------------------------- */
/* CMakeLists.txt                                                             */
/* ------------------------------------------------------------------------- */

/* Path written in a CMakeLists.txt of `dir`: does it designate `file`? */
static int designates(const char *dir, const char *text, size_t n, const char *file) {
    static const char *const variables[] = { "${CMAKE_CURRENT_SOURCE_DIR}/", "${CMAKE_CURRENT_LIST_DIR}/", NULL };
    char *name = xstrndup0(text, n), *joined, *path;
    size_t i, skip = 0;
    int same;
    for (i = 0; variables[i]; ++i) if (!strncmp(name, variables[i], strlen(variables[i]))) skip = strlen(variables[i]);
    joined = path_join0(dir, name + skip);
    path = normalize_path0(joined);
    same = !strcmp(path, file);
    free(path);
    free(joined);
    free(name);
    return same;
}

/* A renamed file, and the build files where its name is looked for. */
typedef struct {
    const char *file, *new_file;
    int dry_run;
} Renaming;

/* Replaces the name of the file in `path` if it is a CMakeLists.txt. */
static void update_cmake(void *ctx, const char *path) {
    const Renaming *r = (const Renaming *)ctx;
    const char *file = r->file, *new_file = r->new_file;
    char *dir;
    const char *ends = " \t\r\n\"();#";
    size_t size, i = 0;
    int changed = 0;
    char *text;
    Str out;
    if (strlen(path) < 14 || strcmp(path + strlen(path) - 14, "CMakeLists.txt")) return;
    dir = path_dirname0(path);
    text = (char *)read_bytes(path, &size);
    str_init(&out);
    while (i < size) {
        size_t n = strcspn(text + i, ends);
        if (n && designates(dir, text + i, n, file)) {
            size_t stem = n - strlen(strrchr(file, '.'));
            str_putn(&out, text + i, stem); /* the path stays as it was written */
            str_put(&out, strrchr(new_file, '.'));
            changed = 1;
        } else str_putn(&out, text + i, n);
        i += n;
        if (i < size) str_ch(&out, text[i++]);
    }
    if (changed) {
        printf("  %s: %s\n", path, new_file);
        if (!r->dry_run) write_bytes(path, out.data, out.len);
    }
    str_free(&out);
    free(text);
    free(dir);
}

/* Every CMakeLists.txt of the project. Its root is the highest directory above
   the file that has one. */
static void update_build_files(const char *file, const char *new_file, int dry_run) {
    char *dir = path_dirname0(file), *root = NULL;
    for (;;) {
        char *cmake = path_join0(dir, "CMakeLists.txt"), *up;
        if (file_exists0(cmake)) { free(root); root = xstrdup0(dir); }
        free(cmake);
        /* a relative path says nothing of the directories above its first one */
        if (!strcmp(dir, ".") || !strcmp(dir, "/") || !strcmp(dir, "..") || (strlen(dir) >= 3 && !strcmp(dir + strlen(dir) - 3, "/.."))) break;
        up = path_dirname0(dir);
        if (!strcmp(up, dir)) { free(up); break; }
        free(dir);
        dir = up;
    }
    if (root) {
        Renaming r;
        r.file = file;
        r.new_file = new_file;
        r.dry_run = dry_run;
        list_files(root, update_cmake, &r);
    }
    free(root);
    free(dir);
}

/* ------------------------------------------------------------------------- */
/* Files                                                                      */
/* ------------------------------------------------------------------------- */

static int has_one_of(const char *path, const char *const *extensions) {
    const char *dot = strrchr(path, '.');
    size_t i;
    for (i = 0; dot && extensions[i]; ++i) if (!strcmp(dot, extensions[i])) return 1;
    return 0;
}

static const char *const source_extensions[] = { ".cpp", ".cc", ".cxx", NULL };
static const char *const header_extensions[] = { ".hpp", ".h", NULL };

/* Checks, renames, and updates the build files. */
static void migrate_file(Migration *m, const char *given) {
    char *file = normalize_path0(given), *new_file;
    const char *dot = strrchr(file, '.');
    FirstError error;
    int header = has_one_of(file, header_extensions);
    Str s;
    str_init(&s);
    if (header) { str_put(&s, file); str_ch(&s, 'e'); }
    else { str_putn(&s, file, (size_t)(dot - file)); str_put(&s, ".cppe"); }
    new_file = str_take(&s);
    if (file_exists0(new_file)) {
        printf("%s: not migrated, %s already exists\n", file, new_file);
        m->refused++;
    } else if (!is_unchanged(file, m->options, &error)) {
        if (error.line) printf("%s:%u: not migrated: %s\n", file, error.line, error.message);
        else printf("%s: not migrated: %s\n", file, error.message);
        m->refused++;
    } else {
        printf("%s -> %s\n", file, new_file);
        if (!m->dry_run && rename(file, new_file) != 0) die("cannot rename '%s': %s", file, strerror(errno));
        update_build_files(file, new_file, m->dry_run);
        m->migrated++;
    }
    free(new_file);
    free(file);
}

static void migrate_listed(void *ctx, const char *path) {
    Migration *m = (Migration *)ctx;
    if (has_one_of(path, source_extensions) || (m->headers && has_one_of(path, header_extensions))) migrate_file(m, path);
}

/* In a directory, headers are only migrated with --headers: moving a header
   concerns every file that includes it. */
int cxxe_migrate(int argc, char **argv, const BuildOptions *o) {
    Migration m;
    int i, given = 0;
    memset(&m, 0, sizeof(m));
    m.options = o;
    for (i = 0; i < argc; ++i) {
        if (!strcmp(argv[i], "--dry-run")) m.dry_run = 1;
        else if (!strcmp(argv[i], "--headers")) m.headers = 1;
        else if (argv[i][0] == '-') return invalid_option(argv[i]);
        else given++;
    }
    if (!given) return command_usage("migrate");
    for (i = 0; i < argc; ++i) {
        if (argv[i][0] == '-') continue;
        if (list_files(argv[i], migrate_listed, &m)) continue; /* a directory */
        if (!file_exists0(argv[i])) die("cannot open '%s'", argv[i]);
        if (has_one_of(argv[i], source_extensions) || has_one_of(argv[i], header_extensions)) migrate_file(&m, argv[i]);
        else { printf("%s: not a C++ file (.cpp, .cc, .cxx, .hpp, .h)\n", argv[i]); m.refused++; }
    }
    printf("%zu file%s %s, %zu refused\n", m.migrated, m.migrated == 1 ? "" : "s", m.dry_run ? "can be migrated" : "migrated", m.refused);
    return m.refused ? 1 : 0;
}
