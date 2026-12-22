/*
 * Driver/Build.c
 *
 * `cxxe build` and `cxxe run` (see Build.h).
 */

#include "Core/Common.h"
#include "Driver/Build.h"
#include "Cli/Cli.h"
#include "CodeGen/CodeGen.h"
#include "Core/FileIo.h"
#include "Core/Memory.h"
#include "Core/Path.h"
#include "Core/StrBuf.h"
#include "Driver/Pipeline.h"
#include "Frontend/IncludeResolver.h"
#include "Runtime/Runtime.h"

#ifdef _WIN32
#include <direct.h>
#include <process.h>
#define RMDIR(path) _rmdir(path)
#define PROCESS_ID() _getpid()
#define EXE_SUFFIX ".exe"
#else
#include <sys/wait.h>
#include <unistd.h>
#define PROCESS_ID() (int)getpid()
#define RMDIR(path) rmdir(path)
#define EXE_SUFFIX ""
#endif

/* Files already generated; `run` removes them at the end. */
typedef struct {
    char **v;
    size_t n;
} PathList;

static void path_list_add(PathList *l, const char *path) {
    l->v = (char **)xrealloc(l->v, (l->n + 1) * sizeof(*l->v));
    l->v[l->n++] = xstrdup0(path);
}

static int path_list_has(const PathList *l, const char *path) {
    size_t i;
    for (i = 0; i < l->n; ++i) if (!strcmp(l->v[i], path)) return 1;
    return 0;
}

static void path_list_free(PathList *l) {
    while (l->n) free(l->v[--l->n]);
    free(l->v);
    l->v = NULL;
}

void build_options_add_include(BuildOptions *o, const char *dir) {
    o->include_dirs = (const char **)xrealloc((void *)o->include_dirs, (o->include_dir_n + 1) * sizeof(*o->include_dirs));
    o->include_dirs[o->include_dir_n++] = dir;
}

static int has_extension(const char *path, const char *ext) {
    size_t n = strlen(path), e = strlen(ext);
    return n > e && strcmp(path + n - e, ext) == 0;
}

static const char *base_name(const char *path) {
    const char *p = path, *b = path;
    for (; *p; ++p) if (*p == '/' || *p == '\\') b = p + 1;
    return b;
}

static char *format_path(const char *fmt, ...) {
    va_list ap;
    int n;
    char *r;
    va_start(ap, fmt);
    n = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    r = (char *)xmalloc((size_t)n + 1);
    va_start(ap, fmt);
    vsnprintf(r, (size_t)n + 1, fmt, ap);
    va_end(ap);
    return r;
}

/* Translates source into output, then the .hppe headers it includes into the
   same tree: `#include "a/b.hppe"` in work/x.cpp becomes work/a/b.hpp. */
static void translate_tree(const char *source, const char *output, const char *work, const BuildOptions *o, PathList *done) {
    IR ir;
    size_t i;
    char *dir = path_dirname0(output);
    if (path_list_has(done, output)) { free(dir); return; }
    if (!make_directories(dir)) die("cannot create directory '%s': %s", dir, strerror(errno));
    path_list_add(done, output);
    build_ir_from_cpp(&ir, source, o->include_dirs, o->include_dir_n);
    emit_exact(&ir, output);
    for (i = 0; i < ir.node_count; ++i) {
        const IRNode *n = &ir.nodes[i];
        char *header, *joined, *target;
        if (n->kind != N_INCLUDE || !n->name || !has_extension(n->name, ".hppe")) continue;
        header = cxxe_resolve_include(source, n->value, o->include_dirs, o->include_dir_n);
        if (!header) continue;
        joined = path_join0(strchr(n->value, '<') ? work : dir, n->name);
        joined[strlen(joined) - 1] = 0; /* .hppe -> .hpp */
        target = normalize_path0(joined);
        translate_tree(header, target, work, o, done);
        free(target);
        free(joined);
        free(header);
    }
    ir_free(&ir);
    free(dir);
}

static void put_argument(Str *cmd, const char *arg) {
    if (cmd->len) str_ch(cmd, ' ');
    str_ch(cmd, '"');
    for (; *arg; ++arg) {
#ifndef _WIN32
        if (strchr("\"\\$`", *arg)) str_ch(cmd, '\\');
#else
        if (*arg == '"') str_ch(cmd, '\\');
#endif
        str_ch(cmd, *arg);
    }
    str_ch(cmd, '"');
}

/* Runs a command line and returns its exit code. */
static int run_shell(const char *command) {
    int status;
#ifdef _WIN32
    /* cmd.exe removes the outer pair of quotes */
    char *quoted = format_path("\"%s\"", command);
    fflush(NULL);
    status = system(quoted);
    free(quoted);
    return status;
#else
    fflush(NULL);
    status = system(command);
    if (status == -1) return 127;
    return WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
#endif
}

static const char *cpp_compiler(void) {
    const char *cxx = getenv("CXX");
    if (cxx && *cxx) return cxx;
#ifdef _WIN32
    return "g++";
#else
    if (run_shell("command -v g++ >/dev/null 2>&1") == 0) return "g++";
    return "clang++";
#endif
}

typedef struct {
    const char **sources;
    size_t source_n;
    const char **extra; /* passed to the C++ compiler */
    size_t extra_n;
    const char *program;
    const char *work;   /* directory of the generated files */
} BuildPlan;

static int build_program(const BuildPlan *plan, const BuildOptions *o, PathList *done) {
    Str cmd;
    size_t i;
    int result;
    const char *cxx = cpp_compiler();
    char *path;
    if (!cxxe_runtime_export(plan->work)) return 1;
    str_init(&cmd);
    /* $CXX may hold a command with arguments (ccache g++). */
    str_put(&cmd, cxx);
    path = format_path("-std=%s", o->standard);
    put_argument(&cmd, path);
    free(path);
    path = format_path("-I%s", plan->work);
    put_argument(&cmd, path);
    free(path);
    path = format_path("-I%s/stde", g_cxxe_executable_dir);
    put_argument(&cmd, path);
    free(path);
    for (i = 0; i < o->include_dir_n; ++i) {
        path = format_path("-I%s", o->include_dirs[i]);
        put_argument(&cmd, path);
        free(path);
    }
    for (i = 0; i < plan->source_n; ++i) {
        const char *source = plan->sources[i];
        char *dir;
        if (!has_extension(source, ".cppe")) { put_argument(&cmd, source); continue; }
        /* the index keeps a/x.cppe and b/x.cppe apart */
        path = format_path("%s/%zu/%.*scpp", plan->work, i, (int)(strlen(base_name(source)) - 4), base_name(source));
        translate_tree(source, path, plan->work, o, done);
        put_argument(&cmd, path);
        free(path);
        /* plain headers next to the source */
        dir = path_dirname0(source);
        path = format_path("-I%s", dir);
        put_argument(&cmd, path);
        free(path);
        free(dir);
    }
    put_argument(&cmd, "-o");
    put_argument(&cmd, plan->program);
    for (i = 0; i < plan->extra_n; ++i) put_argument(&cmd, plan->extra[i]);
    result = run_shell(cmd.data);
    if (result) fprintf(stderr, "cxxe: error: the C++ compiler failed (%s)\n", cxx);
    str_free(&cmd);
    return result ? 1 : 0;
}

int cxxe_build(int argc, char **argv, const BuildOptions *options) {
    BuildOptions o = *options;
    BuildPlan plan;
    PathList done = { NULL, 0 };
    char *program = NULL, *work;
    int i, result;
    memset(&plan, 0, sizeof(plan));
    plan.sources = (const char **)xmalloc(((size_t)argc + 1) * sizeof(*plan.sources));
    plan.extra = (const char **)xmalloc(((size_t)argc + 1) * sizeof(*plan.extra));
    o.include_dirs = NULL;
    o.include_dir_n = 0;
    for (i = 0; i < (int)options->include_dir_n; ++i) build_options_add_include(&o, options->include_dirs[i]);
    for (i = 0; i < argc; ++i) {
        const char *a = argv[i];
        if (!strcmp(a, "--")) { while (++i < argc) plan.extra[plan.extra_n++] = argv[i]; break; }
        if (!strcmp(a, "-o") && i + 1 < argc) plan.program = argv[++i];
        else if (!strcmp(a, "-I") && i + 1 < argc) build_options_add_include(&o, argv[++i]);
        else if (!strncmp(a, "-I", 2) && a[2]) build_options_add_include(&o, a + 2);
        else if (!strncmp(a, "-std=", 5)) o.standard = a + 5;
        else if (a[0] == '-') plan.extra[plan.extra_n++] = a; /* -O2, -Wall, -lfoo... */
        else plan.sources[plan.source_n++] = a;
    }
    if (!plan.source_n) {
        free((void *)plan.sources);
        free((void *)plan.extra);
        free((void *)o.include_dirs);
        return command_usage("build");
    }
    if (!plan.program) { /* named after the first source */
        const char *base = base_name(plan.sources[0]), *dot = strrchr(base, '.');
        program = format_path("%.*s" EXE_SUFFIX, dot ? (int)(dot - base) : (int)strlen(base), base);
        plan.program = program;
    }
    work = format_path("%s.cxxe", plan.program);
    plan.work = work;
    result = build_program(&plan, &o, &done);
    path_list_free(&done);
    free(work);
    free(program);
    free((void *)plan.sources);
    free((void *)plan.extra);
    free((void *)o.include_dirs);
    return result;
}

static const char *temporary_directory(void) {
    static const char *const vars[] = { "TMPDIR", "TEMP", "TMP", NULL };
    size_t i;
    for (i = 0; vars[i]; ++i) { const char *v = getenv(vars[i]); if (v && *v) return v; }
    return "/tmp";
}

int cxxe_run(int argc, char **argv, const BuildOptions *o) {
    BuildPlan plan;
    PathList done = { NULL, 0 };
    char *work, *program, *path;
    const char *source = argc ? argv[0] : NULL;
    size_t k;
    int result, i;
    if (!argc || argv[0][0] == '-') return command_usage("run");
    work = format_path("%s/cxxe-run-%d", temporary_directory(), PROCESS_ID());
    program = format_path("%s/program" EXE_SUFFIX, work);
    memset(&plan, 0, sizeof(plan));
    plan.sources = &source;
    plan.source_n = 1;
    plan.program = program;
    plan.work = work;
    result = build_program(&plan, o, &done);
    if (!result) {
        Str cmd;
        str_init(&cmd);
        for (i = 0; i < argc; ++i) put_argument(&cmd, i ? argv[i] : program);
        result = run_shell(cmd.data);
        str_free(&cmd);
    }
    /* Remove what was written: files, then the directories left empty. */
    remove(program);
    for (k = 0; k < done.n; ++k) {
        remove(done.v[k]);
        path = path_dirname0(done.v[k]);
        while (strlen(path) > strlen(work)) { char *up = path_dirname0(path); RMDIR(path); free(path); path = up; }
        free(path);
    }
    path = path_join0(work, "cxxe_runtime.hpp"); remove(path); free(path);
    path = path_join0(work, "cxxe_runtime.cpp"); remove(path); free(path);
    RMDIR(work);
    path_list_free(&done);
    free(work);
    free(program);
    return result;
}
