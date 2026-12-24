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
#include "Lexer/Lexer.h"
#include "Parser/Parser.h"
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

/* sprintf into a new string. */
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

/* Every translated header, and where it was written. */
typedef struct {
    PathList headers, outputs;
    PathList neighbours; /* directories of the originals, for the plain headers next to them */
    PathList scanned; /* plain C++ files whose includes were followed */
    PathList *files;  /* everything written */
    const char *work;
    const BuildOptions *options;
} Translation;

static void translate_includes(Translation *t, const IR *ir, const char *source, const char *output);

static void ignore_diagnostic(void *ctx, int severity, const char *path, unsigned line, unsigned column, const char *message) {
    (void)ctx; (void)severity; (void)path; (void)line; (void)column; (void)message;
}

/* A C++ file that is not translated may include headers that are. */
static void scan_plain_file(Translation *t, const char *path) {
    IR ir;
    jmp_buf jump;
    path_list_add(&t->scanned, path);
    ir_init(&ir);
    ir.path = xstrdup0(path);
    ir.source = read_bytes(path, &ir.source_size);
    lex_cpp(ir.source, ir.source_size, &ir.tokens);
    /* code that cxxe cannot read is left to the C++ compiler */
    g_cxxe_diag_hook = ignore_diagnostic;
    g_cxxe_fatal_jmp = &jump;
    if (setjmp(jump) == 0) parse_source(&ir);
    g_cxxe_fatal_jmp = NULL;
    g_cxxe_diag_hook = NULL;
    translate_includes(t, &ir, path, NULL);
    ir_free(&ir);
}

/* Translates one file, then the headers it includes. */
static void write_translation(Translation *t, const char *source, const char *output) {
    IR ir;
    char *dir = path_dirname0(output);
    if (!make_directories(dir)) die("cannot create directory '%s': %s", dir, strerror(errno));
    free(dir);
    path_list_add(t->files, output);
    build_ir_from_cpp(&ir, source, t->options->include_dirs, t->options->include_dir_n);
    emit_exact(&ir, output);
    dir = path_dirname0(source);
    if (!path_list_has(&t->neighbours, dir)) path_list_add(&t->neighbours, dir);
    free(dir);
    translate_includes(t, &ir, source, output);
    ir_free(&ir);
}

/* Translates `header` into `output`, once for the whole program. */
static void add_header(Translation *t, const char *header, const char *output) {
    size_t i;
    if (path_list_has(t->files, output)) return;
    for (i = 0; i < t->headers.n && strcmp(t->headers.v[i], header); ++i) {}
    if (i < t->headers.n) {
        /* included from two places: a second copy would escape #pragma once */
        char *first = absolute_path0(t->outputs.v[i]), *dir = path_dirname0(output), *text = format_path("#include \"%s\"\n", first);
        if (!make_directories(dir)) die("cannot create directory '%s': %s", dir, strerror(errno));
        write_bytes(output, text, strlen(text));
        path_list_add(t->files, output);
        free(text);
        free(dir);
        free(first);
        return;
    }
    path_list_add(&t->headers, header);
    path_list_add(&t->outputs, output);
    write_translation(t, header, output);
}

/* Translates the C++Extended headers included by `source`, directly or through
   plain headers. They are written where the C++ compiler looks for them: next
   to the file generated from `source`, or in the work directory, which is in
   its include path, when `source` is compiled as it is (output NULL). */
static void translate_includes(Translation *t, const IR *ir, const char *source, const char *output) {
    size_t i;
    char *dir = output ? path_dirname0(output) : NULL;
    for (i = 0; i < ir->node_count; ++i) {
        const IRNode *n = &ir->nodes[i];
        char *header, *name;
        if (n->kind != N_INCLUDE || !n->name || !n->value || (n->flags & NF_EXTERNAL_DECL)) continue;
        header = cxxe_resolve_include(source, n->value, t->options->include_dirs, t->options->include_dir_n);
        if (!header) continue;
        name = generated_name0(header);
        if (name) {
            char *spelled = generated_name0(n->name);
            char *joined = path_join0(dir && !strchr(n->value, '<') ? dir : t->work, spelled ? spelled : n->name), *target = normalize_path0(joined);
            add_header(t, header, target);
            free(target);
            free(joined);
            free(spelled);
            free(name);
        } else if (!path_list_has(&t->scanned, header)) scan_plain_file(t, header);
        free(header);
    }
    free(dir);
}

/* Adds a quoted argument to a command line for the shell of the system. */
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

/* $CXX, else g++, else clang++. */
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

/* Translates every source, then runs one command that compiles and links
   everything, with the runtime. */
static int build_program(const BuildPlan *plan, const BuildOptions *o, PathList *done) {
    Str cmd;
    size_t i;
    int result;
    const char *cxx = cpp_compiler();
    char *path;
    Translation t;
    if (!cxxe_runtime_export(plan->work)) return 1;
    memset(&t, 0, sizeof(t));
    t.files = done;
    t.work = plan->work;
    t.options = o;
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
        if (!has_extension(source, ".cppe")) {
            put_argument(&cmd, source);
            if (has_extension(source, ".cpp") || has_extension(source, ".cc") || has_extension(source, ".cxx")) scan_plain_file(&t, source);
            continue;
        }
        /* the index keeps a/x.cppe and b/x.cppe apart */
        path = format_path("%s/%zu/%.*scpp", plan->work, i, (int)(strlen(base_name(source)) - 4), base_name(source));
        write_translation(&t, source, path);
        put_argument(&cmd, path);
        free(path);
    }
    for (i = 0; i < t.neighbours.n; ++i) { /* unlike -I, does not hide the standard headers */
        put_argument(&cmd, "-iquote");
        put_argument(&cmd, t.neighbours.v[i]);
    }
    path_list_free(&t.neighbours);
    path_list_free(&t.headers);
    path_list_free(&t.outputs);
    path_list_free(&t.scanned);
    put_argument(&cmd, "-o");
    put_argument(&cmd, plan->program);
    for (i = 0; i < plan->extra_n; ++i) put_argument(&cmd, plan->extra[i]);
#ifdef __linux__
    put_argument(&cmd, "-ldl"); /* <gpu> opens the driver; part of the C library since glibc 2.34 */
#endif
    result = run_shell(cmd.data);
    if (result) fprintf(stderr, "cxxe: error: the C++ compiler failed (%s)\n", cxx);
    str_free(&cmd);
    return result ? 1 : 0;
}

/* Sorts the arguments between sources, options of cxxe, and options for the
   C++ compiler, which are passed on. */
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

/* Builds in a temporary directory, runs the program, removes everything and
   gives its exit code. */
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
