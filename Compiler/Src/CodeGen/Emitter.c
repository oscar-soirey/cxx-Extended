/*
 * CodeGen/Emitter.c
 *
 * Emission driver: copies the source and dispatches CXXE constructs to their
 * emitters (see CodeGenInternal.h).
 */

#include "Core/Common.h"
#include "CodeGen/CodeGenInternal.h"
#include "CodeGen/CodeGen.h"
#include "Core/FileIo.h"
#include "Core/Memory.h"
#include "Sema/Resolve.h"
#include "Sema/TypeLookup.h"

/* ------------------------------------------------------------------------- */
/* Output helpers                                                             */
/* ------------------------------------------------------------------------- */

void put(Emit *e, const char *s) { str_put(e->out, s); }

/* printf into the output. */
void putf(Emit *e, const char *fmt, ...) {
    char buf[1024];
    va_list ap;
    int n;
    va_start(ap, fmt);
    n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (n >= 0 && (size_t)n < sizeof(buf)) { str_put(e->out, buf); return; }
    {
        char *big = (char *)xmalloc((size_t)n + 1);
        va_start(ap, fmt);
        vsnprintf(big, (size_t)n + 1, fmt, ap);
        va_end(ap);
        str_put(e->out, big);
        free(big);
    }
}

/* A string literal containing s. */
void put_c_string(Emit *e, const char *s) {
    str_ch(e->out, '"');
    for (; s && *s; ++s) {
        if (*s == '\\' || *s == '"') str_ch(e->out, '\\');
        if (*s == '\n') str_put(e->out, "\\n");
        else str_ch(e->out, *s);
    }
    str_ch(e->out, '"');
}

static void put_source(Emit *e, size_t from, size_t to) {
    if (to > from && to <= e->ir->source_size) str_putn(e->out, (const char *)e->ir->source + from, to - from);
}

void put_trivia(Emit *e, size_t i) {
    const char *t = i < e->ir->tokens.n ? e->ir->tokens.v[i].trivia : "";
    put(e, e->one_line && *t ? " " : t);
}

/* Outside of a function there is nothing to capture, and [&] is an error. */
const char *lambda_intro(const Emit *e, size_t tok) {
    int64_t body = enclosing_body(e->ir, tok);
    if (body < 0) return "[]";
    return e->ir->nodes[body].tok_b == UINT64_MAX || tok > e->ir->nodes[body].tok_b ? "[&]" : "[]";
}

/* Keeps e->insert sorted: copy_tokens reads it in one pass. */
void add_insertion(Emit *e, size_t tok, char *text) {
    size_t i;
    e->insert = (Insertion *)xrealloc(e->insert, (e->insert_n + 1) * sizeof(*e->insert));
    for (i = e->insert_n; i > 0 && e->insert[i - 1].tok > tok; --i) e->insert[i] = e->insert[i - 1];
    e->insert[i].tok = tok;
    e->insert[i].text = text;
    e->insert_n++;
}

/* ------------------------------------------------------------------------- */
/* Node dispatch                                                              */
/* ------------------------------------------------------------------------- */

/* CXXE headers are translated next to the generated sources, so includes of
   x.hppe and x.he are redirected to x.hpp and x.h. */
static const char *cxxe_extension_end(const char *directive) {
    const char *end = strpbrk(directive, "\"<"), *dot;
    size_t n;
    if (!end) return NULL;
    end = strpbrk(end + 1, "\">");
    if (!end) return NULL;
    for (dot = end; dot > directive && *dot != '.' && *dot != '/'; --dot) {}
    n = (size_t)(end - dot);
    return (n == 5 && !strncmp(dot, ".hppe", 5)) || (n == 3 && !strncmp(dot, ".he", 3)) ? end : NULL;
}

static int includes_cxxe_header(const IRNode *n) { return n->kind == N_INCLUDE && n->value && cxxe_extension_end(n->value) != NULL; }

/* Copies the directive without the final `e` of the extension. */
static void emit_include(Emit *e, const IRNode *n) {
    const char *t = tok_text(&e->ir->tokens, (size_t)n->first_tok), *end = cxxe_extension_end(t);
    str_putn(e->out, t, (size_t)(end - t - 1));
    put(e, end);
}

/* Nodes that change the output. The others only carry information for the
   previous stages: their tokens are copied. */
static int has_emitter(const IR *ir, const IRNode *n) {
    if ((n->flags & NF_EXTERNAL_DECL) || n->first_tok > n->last_tok || n->last_tok >= ir->tokens.n) return 0;
    switch (n->kind) {
    case N_DECORATOR: case N_CUSTOM_DECORATOR: case N_PROPERTY: case N_GET_MEMBER: case N_MATCH_STMT:
    case N_DEFER_STMT: case N_NULL_SAFE: case N_COALESCE: case N_INTERP_STRING: case N_SAFE: case N_SAFE_CHECK:
    case N_SPAWN: case N_PARALLEL: case N_PARALLEL_FOR: case N_GPU_FOR: case N_LOCK: case N_TRY: case N_TRY_VALUE:
        return 1;
    case N_INCLUDE:
        return includes_cxxe_header(n);
    case N_PROPERTY_ACCESS: case N_ASSIGN_EXPR: case N_UNARY_EXPR:
        return (n->flags & NF_PROPERTY_OP) != 0;
    case N_FUNCTION: case N_METHOD:
        return is_decorated_function(ir, n);
    case N_FUNC_CALL:
        return is_factory_call(n) || node_is_named_call(ir, (int64_t)(n - ir->nodes));
    default:
        return 0;
    }
}

/* Translates one construct. Its emitter calls emit_range for the source code
   it contains. */
static void emit_node(Emit *e, const IRNode *n) {
    switch (n->kind) {
    case N_INCLUDE: emit_include(e, n); break;
    case N_PROPERTY: emit_property(e, n); break;
    case N_GET_MEMBER: emit_get_member(e, n); break;
    case N_MATCH_STMT: emit_match(e, n); break;
    case N_DEFER_STMT: emit_defer(e, n); break;
    case N_NULL_SAFE: emit_null_safe(e, n, 0); break;
    case N_COALESCE: emit_coalesce(e, n); break;
    case N_INTERP_STRING: emit_interpolated_string(e, n); break;
    case N_SPAWN: emit_spawn(e, n); break;
    case N_PARALLEL: emit_parallel(e, n); break;
    case N_PARALLEL_FOR: emit_parallel_for(e, n); break;
    case N_GPU_FOR: emit_gpu_for(e, n); break;
    case N_LOCK: emit_lock(e, n); break;
    case N_SAFE_CHECK: emit_safe_check(e, n); break;
    case N_TRY: emit_try(e, n); break;
    case N_TRY_VALUE: emit_try_value(e, n); break;
    case N_PROPERTY_ACCESS: case N_ASSIGN_EXPR: case N_UNARY_EXPR: emit_property_operation(e, n); break;
    case N_FUNCTION: case N_METHOD: emit_decorated_function(e, n); break;
    case N_FUNC_CALL: if (is_factory_call(n)) emit_factory_call(e, n); else emit_named_call(e, n); break;
    default: break; /* decorators, safe: CXXE-only syntax disappears */
    }
}

static const IR *g_sort_ir; /* qsort has no context argument */

/* Order in which emit_range meets the nodes: by position, a node before
   those it contains. */
static int compare_nodes(const void *pa, const void *pb) {
    size_t ia = *(const size_t *)pa, ib = *(const size_t *)pb;
    const IRNode *a = &g_sort_ir->nodes[ia], *b = &g_sort_ir->nodes[ib];
    if (a->first_tok != b->first_tok) return a->first_tok < b->first_tok ? -1 : 1;
    if (a->last_tok != b->last_tok) return a->last_tok > b->last_tok ? -1 : 1; /* outermost first */
    /* a check applies to the result of another construct on the same tokens */
    if ((a->kind == N_SAFE_CHECK) != (b->kind == N_SAFE_CHECK)) return a->kind == N_SAFE_CHECK ? -1 : 1;
    if (a->kind == N_SAFE_CHECK && a->aux != b->aux) return a->aux < b->aux ? -1 : 1;
    return ia < ib ? -1 : ia > ib;
}

/* Sorts once the nodes to emit, so that emit_range can search them quickly. */
void emit_init(Emit *e, const IR *ir, Str *out) {
    size_t i;
    memset(e, 0, sizeof(*e));
    e->ir = ir;
    e->out = out;
    e->order = (size_t *)xmalloc((ir->node_count + 1) * sizeof(*e->order));
    for (i = 0; i < ir->node_count; ++i) {
        if (has_emitter(ir, &ir->nodes[i])) e->order[e->order_n++] = i;
        if (ir->nodes[i].kind == N_ENUMERATOR && !strcmp(ir->nodes[i].name, "dynamic")) e->dynamic_is_a_name = 1;
    }
    g_sort_ir = ir;
    qsort(e->order, e->order_n, sizeof(*e->order), compare_nodes);
}

void emit_free(Emit *e) {
    size_t k;
    for (k = 0; k < e->insert_n; ++k) free(e->insert[k].text);
    free(e->insert);
    free(e->order);
    free(e->registry);
}

/* First entry of e->order whose node starts at or after token a. */
static size_t first_node_from(const Emit *e, size_t a) {
    size_t lo = 0, hi = e->order_n;
    while (lo < hi) {
        size_t mid = (lo + hi) / 2;
        if (e->ir->nodes[e->order[mid]].first_tok < a) lo = mid + 1; else hi = mid;
    }
    return lo;
}

/* ------------------------------------------------------------------------- */
/* Copying tokens                                                             */
/* ------------------------------------------------------------------------- */

/* `dynamic` is a type wherever a type can stand. It stays an ordinary name in
   pure C++ such as `int dynamic = 0; dynamic++;`. */
static int is_dynamic_type(const TokenVec *tv, size_t i) {
    static const char *const not_after[] = { ".", "->", "::", "?->", "int", "bool", "char", "float", "double", "long", "short", "unsigned", "auto", "goto", NULL };
    static const char *const after[] = { "&", "&&", "*", ">", ">>", ",", ")", "(", "{", "...", "const", "volatile", "[", NULL };
    if (!tok_is(tv, i, "dynamic")) return 0;
    if (i > 0 && (tok_is_any(tv, i - 1, not_after) || (tok_is_ident(tv, i - 1) && !tok_is(tv, i - 1, "match") && !tok_is(tv, i - 1, "defer")))) return 0;
    return tok_is_ident(tv, i + 1) || tok_is(tv, i + 1, "operator") || tok_is_any(tv, i + 1, after) || (i > 0 && tok_is(tv, i - 1, "="));
}

/* Replacement of token i, or NULL to copy it. */
static const char *token_replacement(Emit *e, size_t i) {
    const TokenVec *tv = &e->ir->tokens;
    const char *t = tok_text(tv, i);
    int member = i > 0 && (tok_is(tv, i - 1, ".") || tok_is(tv, i - 1, "->") || tok_is(tv, i - 1, "::") || tok_is(tv, i - 1, "?->"));
    size_t k;
    if (e->func_args && !strcmp(t, "...") && i >= 2 && tok_is(tv, i - 1, "(") && tok_is(tv, i - 2, "func") && tok_is(tv, i + 1, ")"))
        return e->func_args;
    if (tv->v[i].kind != TK_IDENTIFIER) return NULL;
    if (!e->dynamic_is_a_name && is_dynamic_type(tv, i)) { e->needs_runtime = 1; return "stde::DynamicValue"; }
    if (member) return NULL;
    if (e->accessor) {
        if (e->in_setter && !strcmp(t, "value")) {
            /* In the setter of a property called `value`, a written `value` is
               the variable and a read one is the assigned value. */
            int written = tok_is_assign_op(tv, i + 1) || tok_is(tv, i + 1, "++") || tok_is(tv, i + 1, "--");
            return !strcmp(e->accessor, "value") && written ? "this->value" : "cxxe_value";
        }
        if (!strcmp(t, e->accessor)) return NULL;
    }
    for (k = e->subst_n; k-- > 0;) if (!strcmp(e->subst[k].name, t)) return e->subst[k].text;
    return NULL;
}

/* Copies tokens that contain no construct. */
static void copy_tokens(Emit *e, size_t a, size_t b) {
    const TokenVec *tv = &e->ir->tokens;
    size_t i, from = (size_t)tv->v[a].byte_start, ins = 0;
    while (ins < e->insert_n && e->insert[ins].tok < a) ins++;
    for (i = a; i <= b; ++i) {
        const char *r = token_replacement(e, i);
        while (ins < e->insert_n && e->insert[ins].tok == i) {
            if (!e->one_line) put_source(e, from, (size_t)tv->v[i].byte_start);
            from = (size_t)tv->v[i].byte_start;
            put(e, e->insert[ins++].text);
        }
        if (e->one_line) {
            put(e, r ? r : tok_text(tv, i));
            if (i < b) put_trivia(e, i + 1);
            continue;
        }
        if (!r) continue;
        put_source(e, from, (size_t)tv->v[i].byte_start);
        put(e, r);
        from = (size_t)tv->v[i].byte_end;
    }
    if (!e->one_line) put_source(e, from, (size_t)tv->v[b].byte_end);
}

/* Emits the k-th node of e->order. */
static void emit_ordered(Emit *e, size_t k) {
    const IRNode *n = &e->ir->nodes[e->order[k]];
    size_t floor = e->floor;
    /* these cover the tokens that they emit themselves */
    if (n->kind == N_SAFE_CHECK || n->kind == N_TRY) e->floor = k + 1;
    emit_node(e, n);
    e->floor = floor;
}

/* Copies a..b. When it meets the first token of a node, it emits the node
   instead and continues after it; the nodes inside are found by the emitter
   of the node, which calls emit_range again. */
void emit_range(Emit *e, size_t a, size_t b) {
    size_t cursor = a, k;
    if (a > b || b >= e->ir->tokens.n) return;
    for (k = first_node_from(e, a); k < e->order_n; ++k) {
        const IRNode *n = &e->ir->nodes[e->order[k]];
        size_t first = (size_t)n->first_tok, last = (size_t)n->last_tok;
        if (first > b) break;
        if (first < cursor || last > b) continue; /* inside a node already emitted, or wider than the range */
        if (n->kind == N_TRY && k < e->floor) continue;
        if (n->kind == N_SAFE_CHECK && (k < e->floor || e->no_checks)) continue;
        if (first > cursor) { copy_tokens(e, cursor, first - 1); put_trivia(e, first); }
        emit_ordered(e, k);
        cursor = last + 1;
        if (cursor <= b) put_trivia(e, cursor);
    }
    if (cursor <= b) copy_tokens(e, cursor, b);
}

/* Redirects the output to a new string for the time of emit_range. */
char *range_text(Emit *e, size_t a, size_t b) {
    Str tmp, *saved = e->out;
    str_init(&tmp);
    e->out = &tmp;
    emit_range(e, a, b);
    e->out = saved;
    return str_take(&tmp);
}

/* ------------------------------------------------------------------------- */
/* Line mapping                                                               */
/* ------------------------------------------------------------------------- */

/* Keeps generated line numbers aligned with the .cppe source: whenever a
   construct expands to a different number of lines, a #line directive restores
   the mapping, so C++ compiler errors point into the .cppe file. */
typedef struct {
    const IR *ir;
    size_t src_scanned, src_lines;  /* newlines in source[0..src_scanned) */
    size_t out_scanned, out_lines;  /* newlines in out[0..out_scanned) */
    long bias;                      /* expected out_lines - src_lines */
} LineSync;

/* #line <line> "<source path>" */
static void put_line_directive(const LineSync *ls, Str *out, size_t line) { put_line(out, ls->ir->path, line); }

void put_line(Str *out, const char *path, size_t line) {
    const char *p;
    char num[32];
    if (out->len && out->data[out->len - 1] != '\n') str_ch(out, '\n');
    snprintf(num, sizeof(num), "#line %zu \"", line);
    str_put(out, num);
    for (p = path; *p; ++p) {
        if (*p == '\\' || *p == '"') str_ch(out, '\\');
        str_ch(out, *p);
    }
    str_put(out, "\"\n");
}

static void count_lines(LineSync *ls, const Str *out) {
    while (ls->out_scanned < out->len) if (out->data[ls->out_scanned++] == '\n') ls->out_lines++;
}

/* Compares the number of lines written and read since the start; writes a
   #line directive when their difference has changed. */
static void line_sync(LineSync *ls, Str *out, size_t src_pos) {
    if (!ls->ir->path) return;
    while (ls->src_scanned < src_pos && ls->src_scanned < ls->ir->source_size)
        if (ls->ir->source[ls->src_scanned++] == '\n') ls->src_lines++;
    count_lines(ls, out);
    if ((long)ls->out_lines - (long)ls->src_lines == ls->bias) return;
    put_line_directive(ls, out, ls->src_lines + 1);
    count_lines(ls, out);
    ls->bias = (long)ls->out_lines - (long)ls->src_lines;
}

/* ------------------------------------------------------------------------- */
/* Whole file                                                                 */
/* ------------------------------------------------------------------------- */

/* Token in front of which the runtime header is included: the first #include,
   so macros defined above it (_USE_MATH_DEFINES...) still apply. */
static size_t prelude_position(const IR *ir) {
    size_t i;
    int guard = tok_text(&ir->tokens, 0)[0] == '#' && strstr(tok_text(&ir->tokens, 0), "ifndef") != NULL, depth = 0;
    for (i = 0; i < ir->tokens.n && ir->tokens.v[i].kind == TK_PP; ++i) {
        const char *t = ir->tokens.v[i].text + 1;
        while (isspace((unsigned char)*t)) t++;
        if (!strncmp(t, "include", 7)) return depth <= guard ? i : 0;
        if (!strncmp(t, "if", 2)) depth++;
        else if (!strncmp(t, "endif", 5)) depth--;
    }
    /* No include: right after the leading directives, unless one is open. */
    return depth <= guard ? i : 0;
}

/* Emits a..b at file level, resynchronising line numbers after each construct. */
static void emit_file_range(Emit *e, LineSync *ls, size_t a, size_t b) {
    size_t cursor = a, k;
    if (a > b) return;
    for (k = first_node_from(e, a); k < e->order_n; ++k) {
        const IRNode *n = &e->ir->nodes[e->order[k]];
        size_t first = (size_t)n->first_tok, last = (size_t)n->last_tok;
        if (first < cursor || last > b) continue;
        if (first > cursor) { copy_tokens(e, cursor, first - 1); put_trivia(e, first); }
        emit_ordered(e, k);
        line_sync(ls, e->out, (size_t)e->ir->tokens.v[last].byte_end);
        cursor = last + 1;
        if (cursor <= b) put_trivia(e, cursor);
    }
    if (cursor <= b) copy_tokens(e, cursor, b);
}

/* Inserts the runtime include (and the forward declaration of this file's
   registration function) at byte `at` of the output. */
static void insert_prelude(const Emit *e, Str *out, size_t at, uint32_t line) {
    Str full;
    LineSync ls;
    memset(&ls, 0, sizeof(ls));
    ls.ir = e->ir;
    str_init(&full);
    str_putn(&full, out->data, at);
    if (at && out->data[at - 1] != '\n') str_ch(&full, '\n');
    str_put(&full, "#include \"cxxe_runtime.hpp\"\n");
    if (e->needs_tasks) str_put(&full, "#include <task>\n");
    if (e->needs_gpu) str_put(&full, "#include <gpu>\n");
    if (e->registry) {
        str_put(&full, "namespace ");
        str_put(&full, e->registry);
        str_put(&full, " { static void register_all(); }\n");
    }
    if (e->ir->path) put_line_directive(&ls, &full, line);
    str_putn(&full, out->data + at, out->len - at);
    str_free(out);
    *out = full;
}

/* The whole file. The runtime #include is added at the end, when it is known
   to be necessary. */
void emit_cpp_to_str(const IR *ir, Str *result) {
    Emit e;
    LineSync ls;
    Str out;
    size_t end = ir->tokens.n - 1, split, at; /* end: TK_EOF */
    memset(&ls, 0, sizeof(ls));
    str_init(&out);
    ls.ir = ir;
    emit_init(&e, ir, &out);
    e.registry = registry_namespace(ir);
    plan_gpu_functions(&e); /* in front of the attributes of the function itself */
    plan_lifecycle_attributes(&e);
    plan_serializers(&e);
    plan_own_members(&e);

    split = prelude_position(ir);
    if (split) { put_trivia(&e, 0); emit_file_range(&e, &ls, 0, split - 1); }
    put_trivia(&e, split);
    at = out.len;
    if (split < end) { emit_file_range(&e, &ls, split, end - 1); put_trivia(&e, end); }
    if (e.registry) emit_registry(&e);
    if (e.needs_runtime || e.needs_tasks || e.needs_gpu || e.registry) insert_prelude(&e, &out, at, ir->tokens.v[split].line);

    emit_free(&e);
    /* Plain C++ is copied byte for byte. Otherwise compiler messages must name
       the .cppe file from the first line on. */
    if (ir->path && (ir->has_own || out.len != ir->source_size || (out.len && memcmp(out.data, ir->source, out.len)))) {
        Str full;
        str_init(&full);
        put_line_directive(&ls, &full, 1);
        str_putn(&full, out.data ? out.data : "", out.len);
        str_free(&out);
        out = full;
    }
    *result = out;
}

void emit_exact(const IR *ir, const char *path) {
    Str out;
    emit_cpp_to_str(ir, &out);
    write_bytes(path, out.data ? out.data : "", out.len);
    str_free(&out);
}
