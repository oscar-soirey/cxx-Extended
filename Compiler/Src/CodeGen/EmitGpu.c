/*
 * CodeGen/EmitGpu.c
 *
 * gpu for (...) body, and the functions marked @gpu.
 *
 * The loop is written twice in a call to <gpu>. The first version is the body
 * as it is, for the processor. The second one describes it for the graphics
 * card: it receives values that note the operations done on them, and its
 * control flow, which C++ would execute, becomes calls.
 *
 *   gpu for (int i = 0; i < n; ++i) if (a[i] > 0) b[i] = a[i] * scale;
 *
 *   [](auto cxxe_k0, auto cxxe_a, auto cxxe_b, auto cxxe_scale) {
 *       const auto i = cxxe_gpu::turn<int>(cxxe_k0);
 *       cxxe_gpu::if_(cxxe_a[i] > 0, [&] { cxxe_b[i] = cxxe_a[i] * cxxe_scale; });
 *   }, a, b, scale
 *
 * The types stay the business of the C++ compiler. This file only has to know
 * the syntax of statements, of the operators that cannot be overloaded, and
 * which names come from outside of the loop.
 */

#include "Core/Common.h"
#include "CodeGen/CodeGenInternal.h"
#include "Core/Memory.h"
#include "Sema/MatchArms.h"
#include "Sema/Resolve.h"
#include "Sema/Safety.h"
#include "Sema/TypeLookup.h"

/* A variable of the program that the loop uses. */
typedef struct {
    char *source; /* how it is written: scale, world.positions */
    char *name;   /* parameter that receives it */
    size_t tok;
    char operation; /* of a variable that all the turns modify, or 0 */
} Captured;

typedef struct {
    Emit *e;
    const TokenVec *tv;
    const char *place;    /* "a gpu for" or "a @gpu function", for the messages */
    int function;
    const char **locals;  /* names declared in the body, innermost last */
    size_t local_n;
    Captured *captured;
    size_t captured_n;
    int depth;            /* loops around the current statement */
    int early;            /* the body can end before its last statement */
    size_t last_statement; /* of a function: its return needs no jump */
    const char *result;   /* type returned by the function */
    size_t line;          /* line of the output, in the numbers of the source */
} Kernel;

static void put_expression(Kernel *k, size_t a, size_t b);
static size_t put_statement(Kernel *k, size_t i, size_t b);
static void put_match(Kernel *k, const IRNode *node);

/* ------------------------------------------------------------------------- */
/* Names                                                                      */
/* ------------------------------------------------------------------------- */

static void declare_local(Kernel *k, const char *name) {
    k->locals = (const char **)xrealloc((void *)k->locals, (k->local_n + 1) * sizeof(*k->locals));
    k->locals[k->local_n++] = name;
}

static int is_local(const Kernel *k, const char *name) {
    size_t i;
    for (i = 0; i < k->local_n; ++i) if (!strcmp(k->locals[i], name)) return 1;
    return 0;
}

/* Tokens a..b as they are, on one line. */
static void put_raw(Kernel *k, size_t a, size_t b) {
    size_t i;
    for (i = a; i <= b; ++i) {
        if (i > a && (*k->tv->v[i].trivia || (tok_is_word(k->tv, i) && tok_is_word(k->tv, i - 1)))) put(k->e, " ");
        put(k->e, tok_text(k->tv, i));
    }
}

/* Parameter for the variable written a..b. The same one is only passed once. */
static Captured *capture(Kernel *k, size_t a, size_t b, char operation) {
    char *source = range_text(k->e, a, b);
    Captured *c;
    size_t i;
    Str name;
    for (i = 0; i < k->captured_n; ++i) {
        c = &k->captured[i];
        if (strcmp(c->source, source)) continue;
        if (c->operation != operation) {
            const size_t at = operation ? a : c->operation ? a : c->tok;
            ir_die_at(k->e->ir, at, "all the turns of a gpu for modify '%s' at the same time: every use must be the same operation, such as '%s += value'", source, source);
        }
        free(source);
        return c;
    }
    str_init(&name);
    str_put(&name, "cxxe_");
    for (i = a; i <= b; ++i) {
        if (tok_is(k->tv, i, "this")) { i++; continue; }
        str_put(&name, tok_is_word(k->tv, i) ? tok_text(k->tv, i) : "_");
    }
    k->captured = (Captured *)xrealloc(k->captured, (k->captured_n + 1) * sizeof(*k->captured));
    c = &k->captured[k->captured_n++];
    c->source = source;
    c->name = str_take(&name);
    c->tok = a;
    c->operation = operation;
    return c;
}

/* The functions of <cmath> and <algorithm> that <gpu> provides. */
static int is_math(const char *name) {
    static const char *const names[] = { "sqrt", "sin", "cos", "tan", "asin", "acos", "atan", "sinh", "cosh", "tanh", "exp", "exp2", "log", "log2", "log10",
        "floor", "ceil", "trunc", "round", "fabs", "abs", "atan2", "pow", "fmod", "fmin", "fmax", "fma", "hypot", "cbrt", "lerp", "min", "max", "clamp",
        "isnan", "isinf", "isfinite", "swap", NULL };
    static const char *const floats[] = { "sqrtf", "sinf", "cosf", "tanf", "expf", "logf", "powf", "fabsf", "floorf", "ceilf", "roundf", "fmodf", "fminf", "fmaxf", "atan2f", NULL };
    size_t i;
    for (i = 0; names[i]; ++i) if (!strcmp(names[i], name)) return 1;
    for (i = 0; floats[i]; ++i) if (!strcmp(floats[i], name)) return 2; /* the C name: the f must be removed */
    return 0;
}

static int is_builtin_type(const TokenVec *tv, size_t i) {
    static const char *const names[] = { "int", "char", "bool", "float", "double", "long", "short", "unsigned", "signed", NULL };
    return tok_is_any(tv, i, names);
}

/* Does the name a..b, `std::uint8_t` or `Vec3`, designate a type? */
static int is_type_name(const Kernel *k, size_t a, size_t b) {
    static const char *const names[] = { "size_t", "ptrdiff_t", "int8_t", "uint8_t", "int16_t", "uint16_t", "int32_t", "uint32_t", "int64_t", "uint64_t", "byte", NULL };
    const IR *ir = k->e->ir;
    const IRIndex *index = ir_index(ir);
    size_t i, last = b;
    if (tok_is(k->tv, b, ">")) { last = tok_template_open(k->tv, b, a); if (last == TOK_NONE || last-- == a) return 0; }
    if (tok_is_any(k->tv, last, names)) return 1;
    for (i = 0; i < index->type_n; ++i) {
        const IRNode *n = &ir->nodes[index->types[i]];
        if (n->name && !strcmp(n->name, tok_text(k->tv, last))) return 1;
    }
    return 0;
}

/* A function that is visible here and has not been prepared for the GPU. */
static void check_callable(const Kernel *k, size_t name, size_t open) {
    const IR *ir = k->e->ir;
    const IRIndex *index = ir_index(ir);
    int found = 0;
    size_t i;
    if (tok_is(k->tv, open + 1, ")")) return; /* it gives a constant */
    for (i = 0; i < index->callable_n; ++i) {
        const IRNode *n = &ir->nodes[index->callables[i]];
        if (n->kind != N_FUNCTION || !n->name || strcmp(n->name, tok_text(k->tv, name))) continue;
        if (n->flags & NF_GPU) return;
        found = 1;
    }
    if (found) ir_die_at(ir, name, "'%s' cannot be called in %s: write @gpu in front of its definition", tok_text(k->tv, name), k->place);
}

/* ------------------------------------------------------------------------- */
/* Expressions                                                                */
/* ------------------------------------------------------------------------- */

/* Next position of a..b outside of any bracket and template list. */
static size_t next_top(const TokenVec *tv, size_t i, size_t b) {
    size_t m = tok_is(tv, i, "<") ? tok_template_close(tv, i, b) : tok_match(tv, i);
    if (tok_is(tv, i, "<") && m != TOK_NONE && !tok_is(tv, m + 1, "(") && !tok_is(tv, m + 1, "{") && !tok_is(tv, m + 1, "::")) m = TOK_NONE;
    return m != TOK_NONE && m > i ? m + 1 : i + 1;
}

/* First (or last) operator `text` of a..b outside of any bracket. */
static size_t find_operator(const TokenVec *tv, size_t a, size_t b, const char *text, int last) {
    size_t i, found = TOK_NONE;
    for (i = a; i <= b; i = next_top(tv, i, b)) {
        if (!tok_is(tv, i, text)) continue;
        found = i;
        if (!last) break;
    }
    return found;
}

/* The `:` of the `?` at i. */
static size_t find_colon(const TokenVec *tv, size_t i, size_t b) {
    int depth = 0;
    for (; i <= b; i = next_top(tv, i, b)) {
        if (tok_is(tv, i, "?")) depth++;
        else if (tok_is(tv, i, ":") && --depth == 0) return i;
    }
    return TOK_NONE;
}

static void put_lambda(Kernel *k, size_t a, size_t b) {
    put(k->e, "[&] { return ");
    put_expression(k, a, b);
    put(k->e, "; }");
}

/* Values between two brackets, each one translated. */
static void put_values(Kernel *k, size_t open, size_t close) {
    size_t next = open + 1, s, e;
    int first = 1;
    if (close == open + 1) return;
    while (tok_next_item(k->tv, &next, close - 1, 1, &s, &e)) {
        if (!first) put(k->e, ", ");
        first = 0;
        if (tok_is_ident(k->tv, s) && tok_is(k->tv, s + 1, "=") && !is_local(k, tok_text(k->tv, s)))
            ir_die_at(k->e->ir, s, "named arguments cannot be used in %s: give the values in the order of the parameters", k->place);
        if (tok_is(k->tv, s, ".")) ir_die_at(k->e->ir, s, "named members cannot be used in %s: give the values in the order of the members", k->place);
        put_expression(k, s, e);
    }
}

/* make<T>(values): T(x), T{a, b}, static_cast<T>(x) */
static void put_make(Kernel *k, size_t type_a, size_t type_b, size_t open, size_t close) {
    put(k->e, "cxxe_gpu::make<");
    put_raw(k, type_a, type_b);
    put(k->e, ">(");
    put_values(k, open, close);
    put(k->e, ")");
}

/* After the operators in front of it, the last token of an operand. */
static size_t operand_end(const Kernel *k, size_t i, size_t b) {
    static const char *const prefix[] = { "+", "-", "!", "~", "++", "--", NULL };
    size_t end;
    while (i < b && tok_is_any(k->tv, i, prefix)) i++;
    end = tok_postfix_end(k->tv, i, b);
    if (tok_is(k->tv, end + 1, "{") && end < b) { size_t m = tok_match(k->tv, end + 1); if (m != TOK_NONE && m <= b) end = m; }
    return end;
}

/* (float)x */
static int is_cast(const Kernel *k, size_t open, size_t close, size_t b) {
    static const char *const more[] = { "(", "-", "+", "!", "~", NULL };
    const TokenVec *tv = k->tv;
    size_t i = open + 1, end;
    if (close >= b || close == open + 1) return 0;
    while (tok_is(tv, i, "const")) i++;
    end = type_end(tv, i, close - 1);
    if (end != close) return 0;
    if (is_builtin_type(tv, i)) return 1;
    if (tok_is_ident(tv, close + 1) || tv->v[close + 1].kind == TK_NUMBER) return 1;
    return tok_is_any(tv, close + 1, more) && is_type_name(k, i, close - 1);
}

/* A call whose function is the name a..name. Returns its closing bracket. */
static size_t put_call(Kernel *k, size_t a, size_t name, size_t open) {
    const TokenVec *tv = k->tv;
    size_t close = tok_match(tv, open), last = name, args_a = TOK_NONE;
    const char *text;
    int in_std, qualified, math;
    if (tok_is(tv, name, ">")) { args_a = tok_template_open(tv, name, a); last = args_a - 1; } /* f<T>(x) */
    text = tok_text(tv, last);
    in_std = tok_is(tv, a, "std") || (tok_is(tv, a, "::") && tok_is(tv, a + 1, "std"));
    qualified = last != a;
    if (!qualified && is_local(k, text)) ir_die_at(k->e->ir, a, "'%s' cannot be called in %s: only @gpu functions can", text, k->place);
    if (is_type_name(k, a, name)) { put_make(k, a, name, open, close); return close; }
    math = is_math(text);
    if (math && (in_std || !qualified || (last == a + 1 && tok_is(tv, a, "::")))) {
        putf(k->e, "cxxe_gpu::%.*s(", (int)strlen(text) - (math == 2), text);
        if (args_a != TOK_NONE) { /* std::max<float>(a, b): the type is the one of the values */
            size_t next = open + 1, s, e;
            int first = 1;
            while (close > open + 1 && tok_next_item(tv, &next, close - 1, 1, &s, &e)) {
                put(k->e, first ? "cxxe_gpu::make<" : ", cxxe_gpu::make<");
                first = 0;
                put_raw(k, args_a + 1, name - 1);
                put(k->e, ">(");
                put_expression(k, s, e);
                put(k->e, ")");
            }
        } else put_values(k, open, close);
        put(k->e, ")");
        return close;
    }
    if (in_std && !tok_is(tv, open + 1, ")")) ir_die_at(k->e->ir, last, "'std::%s' does not exist on a GPU", text);
    if (!in_std && !tok_is(tv, a, "stde")) check_callable(k, last, open);
    put_raw(k, a, name);
    put(k->e, "(");
    put_values(k, open, close);
    put(k->e, ")");
    return close;
}

/* The match that starts at i, or NULL. */
static const IRNode *match_at(const Kernel *k, size_t i) {
    const IR *ir = k->e->ir;
    size_t n;
    if (!tok_is(k->tv, i, "match")) return NULL;
    for (n = 0; n < ir->node_count; ++n) if (ir->nodes[n].kind == N_MATCH_STMT && !(ir->nodes[n].flags & NF_EXTERNAL_DECL) && ir->nodes[n].first_tok == i) return &ir->nodes[n];
    return NULL;
}

/* One operand with what follows it, from i: a[i].x, f(y), (z), 3. Returns its
   last token. */
static size_t put_operand(Kernel *k, size_t i, size_t b) {
    static const char *const refused[][2] = {
        { "new", "a GPU cannot allocate memory" }, { "delete", "a GPU cannot free memory" }, { "throw", "a GPU cannot throw exceptions" }, { "try", "a GPU has no exceptions" },
        { "nullptr", "there are no pointers on a GPU" }, { "reinterpret_cast", "there are no pointers on a GPU" }, { "const_cast", "there are no pointers on a GPU" },
        { "dynamic_cast", "there are no pointers on a GPU" }, { "spawn", "a GPU cannot start tasks" },
        { "typeid", "types are not known there" }, { "co_await", "a GPU has no coroutines" }, { NULL, NULL } };
    const TokenVec *tv = k->tv;
    const IR *ir = k->e->ir;
    Str *out = k->e->out, text;
    size_t end = i, r, close;
    for (r = 0; refused[r][0]; ++r)
        if (tok_is(tv, i, refused[r][0]) && (is_cpp_keyword(refused[r][0]) || tok_is_word(tv, i + 1))) ir_die_at(ir, i, "'%s' cannot be used in %s: %s", refused[r][0], k->place, refused[r][1]);
    str_init(&text);
    k->e->out = &text;
    if (match_at(k, i)) {
        put_match(k, match_at(k, i));
        end = (size_t)match_at(k, i)->last_tok;
    } else if (tv->v[i].kind == TK_NUMBER || tv->v[i].kind == TK_CHAR || tok_is(tv, i, "true") || tok_is(tv, i, "false")) put(k->e, tok_text(tv, i));
    else if (tv->v[i].kind == TK_STRING || tv->v[i].kind == TK_INTERP_BEGIN) ir_die_at(ir, i, "text cannot be used in %s", k->place);
    else if (tok_is(tv, i, "(")) {
        close = tok_match(tv, i);
        if (is_cast(k, i, close, b)) {
            end = operand_end(k, close + 1, b);
            put(k->e, "cxxe_gpu::make<");
            put_raw(k, i + 1, close - 1);
            put(k->e, ">(");
            put_expression(k, close + 1, end);
            put(k->e, ")");
        } else {
            put(k->e, "(");
            put_expression(k, i + 1, close - 1);
            put(k->e, ")");
            end = close;
        }
    } else if (tok_is(tv, i, "static_cast")) {
        close = tok_template_close(tv, i + 1, b);
        if (close == TOK_NONE || !tok_is(tv, close + 1, "(")) ir_die_at(ir, i, "unterminated static_cast");
        end = tok_match(tv, close + 1);
        put_make(k, i + 2, close - 1, close + 1, end);
    } else if (tok_is(tv, i, "sizeof") || tok_is(tv, i, "alignof")) {
        end = tok_is(tv, i + 1, "(") ? tok_match(tv, i + 1) : tok_postfix_end(tv, i + 1, b);
        put_raw(k, i, end);
    } else if (is_builtin_type(tv, i)) {
        while (is_builtin_type(tv, end + 1)) end++;
        if (!tok_is(tv, end + 1, "(") && !tok_is(tv, end + 1, "{")) ir_die_at(ir, i, "this declaration cannot be translated for a GPU");
        close = tok_match(tv, end + 1);
        put_make(k, i, end, end + 1, close);
        end = close;
    } else if (tok_is(tv, i, "[")) ir_die_at(ir, i, "a lambda cannot be used in %s: write a @gpu function", k->place);
    else if (tok_is(tv, i, "{")) ir_die_at(ir, i, "write the type in front of the values: T{...}");
    else if (tok_is(tv, i, "*") || tok_is(tv, i, "&")) ir_die_at(ir, i, "there are no pointers on a GPU: use an index");
    else if (tok_is_ident(tv, i) || tok_is(tv, i, "::") || tok_is(tv, i, "this")) {
        const int alone = !tok_is(tv, i, "::");
        size_t name = alone ? i : i + 1, m;
        while (tok_is(tv, name + 1, "::") && tok_is_ident(tv, name + 2)) name += 2;
        m = tok_is(tv, name + 1, "<") ? tok_template_close(tv, name + 1, b) : TOK_NONE;
        if (m != TOK_NONE && (tok_is(tv, m + 1, "(") || tok_is(tv, m + 1, "{") || name > i)) name = m;
        while (tok_is(tv, name + 1, "::") && tok_is_ident(tv, name + 2)) name += 2; /* std::numeric_limits<float>::max */
        if (tok_is(tv, name + 1, "(") && m != TOK_NONE && name > m) { /* a constant */
            end = tok_match(tv, name + 1);
            put_raw(k, i, end);
        } else if (tok_is(tv, name + 1, "(")) end = put_call(k, i, name, name + 1);
        else if (tok_is(tv, name + 1, "{") && !(name == i && is_local(k, tok_text(tv, i)))) {
            end = tok_match(tv, name + 1);
            put_make(k, i, name, name + 1, end);
        } else if (name != i) { /* Color::Red, Config::width */
            if (tok_is(tv, i, "std") && (tok_is(tv, name, "cout") || tok_is(tv, name, "cerr") || tok_is(tv, name, "endl"))) ir_die_at(ir, i, "%s cannot print", k->place);
            put_raw(k, i, name);
            end = name;
        }
        else if (is_local(k, tok_text(tv, i)) || (k->function && !tok_is(tv, i, "this"))) put(k->e, tok_text(tv, i));
        else if (k->function) ir_die_at(ir, i, "'this' cannot be used in %s", k->place);
        else { /* a variable from outside, up to its first index */
            while (end + 2 <= b && (tok_is(tv, end + 1, ".") || tok_is(tv, end + 1, "->")) && tok_is_ident(tv, end + 2) && !tok_is(tv, end + 3, "(")) end += 2;
            if (tok_is(tv, i, "this") && end == i) ir_die_at(ir, i, "'this' cannot be used alone in %s", k->place);
            put(k->e, capture(k, i, end, 0)->name);
        }
    } else ir_die_at(ir, i, "'%s' cannot be translated for a GPU", tok_text(tv, i));

    while (end < b) { /* what follows */
        if (tok_is(tv, end + 1, "[")) {
            close = tok_match(tv, end + 1);
            put(k->e, "[");
            put_expression(k, end + 2, close - 1);
            put(k->e, "]");
            end = close;
        } else if (tok_is(tv, end + 1, ".") && tok_is_word(tv, end + 2)) {
            const char *member = tok_text(tv, end + 2);
            if (tok_is(tv, end + 3, "(")) {
                if (strcmp(member, "size") && strcmp(member, "length") && strcmp(member, "empty")) ir_die_at(ir, end + 2, "the method '%s' cannot be called in %s: write a @gpu function", member, k->place);
                putf(k->e, ".%s()", strcmp(member, "empty") ? "size" : "empty");
                end = tok_match(tv, end + 3);
            } else {
                Str object = text;
                str_init(&text);
                put(k->e, "cxxe_gpu::field(");
                put(k->e, object.data);
                putf(k->e, ", [](auto& cxxe_o) -> auto& { return cxxe_o.%s; })", member);
                str_free(&object);
                end += 2;
            }
        } else if (tok_is(tv, end + 1, "++") || tok_is(tv, end + 1, "--")) { put(k->e, tok_text(tv, end + 1)); end++; }
        else if (tok_is(tv, end + 1, "->")) ir_die_at(ir, end + 1, "there are no pointers on a GPU: use an index");
        else if (tok_is(tv, end + 1, "(")) ir_die_at(ir, end + 1, "only a @gpu function can be called in %s", k->place);
        else break;
    }
    k->e->out = out;
    put(k->e, text.data ? text.data : "");
    str_free(&text);
    return end;
}

/* Is a..b the plain name of a variable declared outside of the loop? */
static int is_outer_name(const Kernel *k, size_t a, size_t b) {
    return !k->function && a == b && tok_is_ident(k->tv, a) && !is_local(k, tok_text(k->tv, a));
}

/* total += x, best = std::max(best, x): the turns combine their values. */
static void put_reduction(Kernel *k, size_t name, size_t op, size_t a, size_t b) {
    const TokenVec *tv = k->tv;
    static const char *const known[] = { "+=", "-=", "++", "--", "*=", "&=", "|=", "^=", NULL };
    const char *text = tok_text(tv, name);
    if (tok_is_any(tv, op, known)) {
        const char symbol = tok_is(tv, op, "-=") || tok_is(tv, op, "++") || tok_is(tv, op, "--") ? '+' : tok_text(tv, op)[0];
        Captured *c = capture(k, name, name, symbol);
        putf(k->e, "%s ", c->name);
        if (tok_is(tv, op, "++") || tok_is(tv, op, "--")) { put(k->e, tok_is(tv, op, "++") ? "+= 1" : "-= 1"); return; }
        putf(k->e, "%s ", tok_text(tv, op));
        put_expression(k, a, b);
        return;
    }
    if (tok_is(tv, op, "=")) {
        size_t f = tok_is(tv, a, "std") && tok_is(tv, a + 1, "::") ? a + 2 : a, s, e, x = TOK_NONE, y = TOK_NONE, next, count = 0;
        const int low = tok_is(tv, f, "min");
        if ((low || tok_is(tv, f, "max")) && tok_is(tv, f + 1, "(") && tok_match(tv, f + 1) == b) {
            for (next = f + 2; tok_next_item(tv, &next, b - 1, 1, &s, &e); ++count) {
                if (s == e && tok_is(tv, s, text)) continue;
                x = s;
                y = e;
            }
            if (count == 2 && x != TOK_NONE) {
                char *variable = xstrdup0(capture(k, name, name, low ? '<' : '>')->name);
                putf(k->e, "%s = cxxe_gpu::%s(%s, ", variable, low ? "min" : "max", variable);
                put_expression(k, x, y);
                put(k->e, ")");
                free(variable);
                return;
            }
        }
    }
    ir_die_at(k->e->ir, name, "all the turns of a gpu for would modify '%s' at the same time: write '%s += value', '%s = std::max(%s, value)', or an element for each turn", text, text, text, text);
}

/* A comparison, an assignment, a computation... The operators keep their
   place, except those that C++ does not let us define. */
static void put_expression(Kernel *k, size_t a, size_t b) {
    static const char *const prefix[] = { "+", "-", "!", "~", "++", "--", NULL };
    static const char *const binary[] = { "+", "-", "*", "/", "%", "&", "|", "^", "<<", ">>", "<", ">", "<=", ">=", "==", "!=", NULL };
    const TokenVec *tv = k->tv;
    const IR *ir = k->e->ir;
    size_t i;
    if (a > b) return;
    if ((i = find_operator(tv, a, b, ",", 0)) != TOK_NONE) {
        put_expression(k, a, i - 1);
        put(k->e, ", ");
        put_expression(k, i + 1, b);
        return;
    }
    for (i = a; i <= b; i = next_top(tv, i, b)) {
        if (tok_is(tv, i, "?") || !tok_is_assign_op(tv, i)) { if (tok_is(tv, i, "?")) break; continue; }
        if (is_outer_name(k, a, i - 1)) { put_reduction(k, a, i, i + 1, b); return; }
        if (tok_is(tv, i + 1, "{")) ir_die_at(ir, i + 1, "write the type in front of the values: T{...}");
        put_expression(k, a, i - 1);
        putf(k->e, " %s ", tok_text(tv, i));
        put_expression(k, i + 1, b);
        return;
    }
    if ((i = find_operator(tv, a, b, "?", 0)) != TOK_NONE) {
        size_t colon = find_colon(tv, i, b);
        if (colon == TOK_NONE) ir_die_at(ir, i, "'?' without ':'");
        put(k->e, "cxxe_gpu::select(");
        put_expression(k, a, i - 1);
        put(k->e, ", ");
        put_lambda(k, i + 1, colon - 1);
        put(k->e, ", ");
        put_lambda(k, colon + 1, b);
        put(k->e, ")");
        return;
    }
    if ((i = find_operator(tv, a, b, "||", 1)) != TOK_NONE || (i = find_operator(tv, a, b, "&&", 1)) != TOK_NONE) {
        put(k->e, tok_is(tv, i, "||") ? "cxxe_gpu::either(" : "cxxe_gpu::both(");
        put_expression(k, a, i - 1);
        put(k->e, ", ");
        put_lambda(k, i + 1, b);
        put(k->e, ")");
        return;
    }
    if ((tok_is(tv, a, "++") || tok_is(tv, a, "--")) && is_outer_name(k, a + 1, b)) { put_reduction(k, b, a, 1, 0); return; }
    if ((tok_is(tv, b, "++") || tok_is(tv, b, "--")) && b > a && is_outer_name(k, a, b - 1)) { put_reduction(k, a, b, 1, 0); return; }
    for (i = a;;) {
        while (i < b && tok_is_any(tv, i, prefix)) {
            if ((tok_is(tv, i, "++") || tok_is(tv, i, "--")) && is_outer_name(k, i + 1, i + 1) && !tok_is(tv, i + 2, "[") && !tok_is(tv, i + 2, "."))
                ir_die_at(ir, i + 1, "all the turns of a gpu for modify '%s': its value cannot be used here", tok_text(tv, i + 1));
            putf(k->e, " %s", tok_text(tv, i++));
        }
        i = put_operand(k, i, b) + 1;
        if (i > b) return;
        if (!tok_is_any(tv, i, binary) || i == b) ir_die_at(ir, i, "'%s' cannot be translated for a GPU", tok_text(tv, i));
        putf(k->e, " %s ", tok_text(tv, i++));
    }
}

/* ------------------------------------------------------------------------- */
/* Statements                                                                 */
/* ------------------------------------------------------------------------- */

/* Goes to the line of token i, so that the errors of the C++ compiler are
   shown there. */
static void follow_line(Kernel *k, size_t i) {
    const size_t line = k->tv->v[i].line;
    if (!k->line) return;
    if (line > k->line && line < k->line + 20) for (; k->line < line; ++k->line) put(k->e, "\n");
    else if (line != k->line) { put(k->e, "\n"); put_line(k->e->out, k->e->ir->path ? k->e->ir->path : "", line); k->line = line; }
}

/* Variables declared by a..b (without the `;`). Returns 0 when it is not a
   declaration. */
static int put_declaration(Kernel *k, size_t a, size_t b) {
    const TokenVec *tv = k->tv;
    LocalVar *vars;
    size_t n, i, j, type_a, type_b;
    if (tok_is(tv, a, "[") && tok_is(tv, a + 1, "[")) a = tok_match(tv, a) + 1; /* [[maybe_unused]] */
    n = local_variables(tv, a, b, &vars);
    if (!n) return 0;
    type_a = vars[0].type_a;
    type_b = vars[0].type_b;
    for (j = type_a; j <= type_b; ++j) {
        if (tok_is(tv, j, "static") || tok_is(tv, j, "thread_local")) ir_die_at(k->e->ir, j, "a %s variable cannot be used in %s", tok_text(tv, j), k->place);
        if (tok_is(tv, j, "constexpr")) { /* an ordinary constant */
            put_raw(k, a, b);
            put(k->e, ";");
            for (i = 0; i < n; ++i) declare_local(k, tok_text(tv, vars[i].name));
            free(vars);
            return 1;
        }
    }
    while (tok_is(tv, type_a, "const")) type_a++;
    while (type_b > type_a && tok_is(tv, type_b, "const")) type_b--;
    for (i = 0; i < n; ++i) {
        const LocalVar *v = &vars[i];
        const char *name = tok_text(tv, v->name);
        const int is_auto = tok_is(tv, type_a, "auto"), empty = v->init_a > v->init_b;
        size_t from = v->init_a, to = v->init_b;
        if (v->pointer) ir_die_at(k->e->ir, v->name, "there are no pointers on a GPU: use an index");
        if (v->binding) ir_die_at(k->e->ir, v->name, "structured bindings cannot be used in %s", k->place);
        if (i) put(k->e, " ");
        putf(k->e, "[[maybe_unused]] const auto %s = cxxe_gpu::", name);
        if (v->reference) put(k->e, "refer(");
        else if (is_auto) put(k->e, "copy(");
        else {
            put(k->e, "var<");
            put_raw(k, type_a, type_b);
            for (j = v->name + 1; tok_is(tv, j, "["); j = tok_match(tv, j) + 1) put_raw(k, j, tok_match(tv, j));
            put(k->e, ">(");
        }
        if (!empty && tok_is(tv, from, "{") && tok_match(tv, from) == to) { from++; to--; } /* = { a, b } */
        if (!empty && from <= to) put_values(k, from - 1, to + 1);
        put(k->e, ");");
        declare_local(k, name); /* after its value: `int x = x` is not ours */
    }
    free(vars);
    return 1;
}

/* The `;` at the end of the statement that starts at i. */
static size_t simple_end(const TokenVec *tv, size_t i, size_t b) {
    while (i <= b && !tok_is(tv, i, ";")) {
        size_t m = tok_match(tv, i);
        i = m != TOK_NONE && m > i ? m + 1 : i + 1;
    }
    return i;
}

/* `[&] { statement }`, with its own names. */
static size_t put_block(Kernel *k, size_t i, size_t b) {
    size_t names = k->local_n, end;
    put(k->e, "[&] { ");
    end = put_statement(k, i, b);
    put(k->e, " }");
    k->local_n = names;
    return end;
}

static size_t put_if(Kernel *k, size_t i, size_t b) {
    const TokenVec *tv = k->tv;
    int constant = tok_is(tv, i + 1, "constexpr");
    size_t open = i + 1 + (size_t)constant, close = tok_match(tv, open), semi, first = open + 1, end, names = k->local_n;
    if (!tok_is(tv, open, "(") || close == TOK_NONE) ir_die_at(k->e->ir, i, "unterminated if");
    semi = simple_end(tv, first, close);
    put(k->e, "{ ");
    if (semi < close) { /* if (init; condition) */
        if (!put_declaration(k, first, semi - 1)) { put_expression(k, first, semi - 1); put(k->e, ";"); }
        put(k->e, " ");
        first = semi + 1;
    }
    {
        LocalVar *vars;
        const size_t n = local_variables(tv, first, close - 1, &vars);
        free(vars);
        if (n && vars) ir_die_at(k->e->ir, first, "write this declaration before the condition: if (T x = ...; x)");
    }
    put(k->e, constant ? "if constexpr (" : "cxxe_gpu::if_(");
    if (constant) put_raw(k, first, close - 1); else put_expression(k, first, close - 1);
    if (constant) {
        put(k->e, ") { ");
        end = put_statement(k, close + 1, b);
        put(k->e, " }");
        if (tok_is(tv, end + 1, "else") && end + 2 <= b) { put(k->e, " else { "); end = put_statement(k, end + 2, b); put(k->e, " }"); }
        put(k->e, " }");
    } else {
        put(k->e, ", ");
        end = put_block(k, close + 1, b);
        if (tok_is(tv, end + 1, "else") && end + 2 <= b) { put(k->e, ", "); end = put_block(k, end + 2, b); }
        put(k->e, "); }");
    }
    k->local_n = names;
    return end;
}

static size_t put_for(Kernel *k, size_t i, size_t b) {
    const TokenVec *tv = k->tv;
    size_t open = i + 1, close = tok_match(tv, open), first, second, end, names = k->local_n;
    LocalVar *vars;
    if (!tok_is(tv, open, "(") || close == TOK_NONE) ir_die_at(k->e->ir, i, "unterminated for");
    k->depth++;
    first = simple_end(tv, open + 1, close);
    if (first >= close) { /* for (T x : range) */
        const size_t n = local_variables(tv, open + 1, close - 1, &vars);
        const char *name;
        if (n != 1 || !vars[0].range_for) ir_die_at(k->e->ir, i, "this loop cannot be translated for a GPU");
        name = tok_text(tv, vars[0].name);
        put(k->e, "cxxe_gpu::each(");
        put_expression(k, vars[0].init_a, vars[0].init_b);
        putf(k->e, ", [&](const auto& cxxe_x) { [[maybe_unused]] const auto %s = cxxe_gpu::", name);
        if (vars[0].reference) put(k->e, "refer(cxxe_x); ");
        else if (tok_is(tv, vars[0].type_b, "auto")) put(k->e, "copy(cxxe_x); ");
        else { put(k->e, "var<"); put_raw(k, vars[0].type_a, vars[0].type_b); put(k->e, ">(cxxe_x); "); }
        free(vars);
        declare_local(k, name);
        end = put_statement(k, close + 1, b);
        put(k->e, " });");
    } else {
        second = simple_end(tv, first + 1, close);
        if (second >= close) ir_die_at(k->e->ir, i, "this loop cannot be translated for a GPU");
        put(k->e, "{ ");
        if (first > open + 1 && !put_declaration(k, open + 1, first - 1)) { put_expression(k, open + 1, first - 1); put(k->e, ";"); }
        put(k->e, " cxxe_gpu::loop(");
        if (second > first + 1) put_lambda(k, first + 1, second - 1); else put(k->e, "[] { return true; }");
        put(k->e, ", [&] { ");
        put_expression(k, second + 1, close - 1);
        put(k->e, "; }, ");
        end = put_block(k, close + 1, b);
        put(k->e, "); }");
    }
    k->depth--;
    k->local_n = names;
    return end;
}

/* Writes the statement at i and returns its last token. */
static size_t put_statement(Kernel *k, size_t i, size_t b) {
    static const char *const refused[][2] = {
        { "switch", "use if and else" }, { "goto", "use a loop" }, { "try", "a GPU has no exceptions" }, { "defer", "write it at the end" },
        { "parallel", "the turns already run at the same time" }, { "spawn", "a GPU cannot start tasks" }, { "lock", "use stde::atomic_add, or an element for each turn" },
        { "co_return", "a GPU has no coroutines" }, { "co_yield", "a GPU has no coroutines" }, { "asm", "it only exists on the processor" }, { "struct", "declare it before" },
        { "class", "declare it before" }, { "union", "it has no equivalent there" }, { "safe", "accesses are not checked there" }, { "unsafe", "nothing is checked there" }, { NULL, NULL } };
    const TokenVec *tv = k->tv;
    size_t end, close, r;
    if (i > b) return b;
    follow_line(k, i);
    if (tv->v[i].kind == TK_PP) ir_die_at(k->e->ir, i, "preprocessor directives cannot be used in %s", k->place);
    for (r = 0; refused[r][0]; ++r) {
        if (!tok_is(tv, i, refused[r][0])) continue;
        if (!is_cpp_keyword(refused[r][0]) && !tok_is_ident(tv, i + 1) && !tok_is(tv, i + 1, "{") && !tok_is(tv, i + 1, "for") &&
            !(tok_is(tv, i, "lock") && tok_is(tv, i + 1, "(") && tok_is(tv, tok_match(tv, i + 1) + 1, "{"))) continue; /* an ordinary name */
        ir_die_at(k->e->ir, i, "'%s' cannot be used in %s: %s", refused[r][0], k->place, refused[r][1]);
    }
    if (tok_is(tv, i, "{")) {
        const size_t names = k->local_n;
        close = tok_match(tv, i);
        put(k->e, "{ ");
        for (end = i; end + 1 < close;) { end = put_statement(k, end + 1, close - 1); put(k->e, " "); }
        put(k->e, "}");
        k->local_n = names;
        return close;
    }
    if (tok_is(tv, i, ";")) { put(k->e, ";"); return i; }
    if (match_at(k, i)) { put_match(k, match_at(k, i)); return (size_t)match_at(k, i)->last_tok; }
    if (tok_is(tv, i, "if")) return put_if(k, i, b);
    if (tok_is(tv, i, "for")) return put_for(k, i, b);
    if (tok_is(tv, i, "while")) {
        close = tok_match(tv, i + 1);
        k->depth++;
        put(k->e, "cxxe_gpu::loop(");
        put_lambda(k, i + 2, close - 1);
        put(k->e, ", [] {}, ");
        end = put_block(k, close + 1, b);
        put(k->e, ");");
        k->depth--;
        return end;
    }
    if (tok_is(tv, i, "do")) {
        k->depth++;
        put(k->e, "cxxe_gpu::loop_once(");
        end = put_block(k, i + 1, b);
        k->depth--;
        if (!tok_is(tv, end + 1, "while") || !tok_is(tv, end + 2, "(")) ir_die_at(k->e->ir, i, "'do' without 'while'");
        close = tok_match(tv, end + 2);
        put(k->e, ", ");
        put_lambda(k, end + 3, close - 1);
        put(k->e, ");");
        return tok_is(tv, close + 1, ";") ? close + 1 : close;
    }
    end = simple_end(tv, i, b);
    if (end > b) ir_die_at(k->e->ir, i, "unterminated statement");
    if (tok_is(tv, i, "break") || tok_is(tv, i, "continue")) {
        if (tok_is(tv, i, "continue") && !k->depth) k->early = 1;
        putf(k->e, "cxxe_gpu::%s_();", tok_text(tv, i));
    } else if (tok_is(tv, i, "return")) {
        if (!k->function) ir_die_at(k->e->ir, i, "'return' cannot leave a gpu for");
        if (end != k->last_statement) k->early = 1;
        put(k->e, "cxxe_return(");
        if (tok_is(tv, i + 1, "{")) { putf(k->e, "cxxe_gpu::make<%s>(", k->result); put_values(k, i + 1, tok_match(tv, i + 1)); put(k->e, ")"); } /* return {a, b}; */
        else put_expression(k, i + 1, end - 1);
        put(k->e, ");");
    } else if (tok_is(tv, i, "using") || tok_is(tv, i, "typedef") || tok_is(tv, i, "static_assert")) put_raw(k, i, end);
    else if (!put_declaration(k, i, end - 1)) { put_expression(k, i, end - 1); put(k->e, ";"); }
    return end;
}

/* The condition of a case on the variable cxxe_m<id>. */
static void put_case(Kernel *k, const MatchArm *arm, unsigned id) {
    const TokenVec *tv = k->tv;
    Str text, *out = k->e->out;
    str_init(&text);
    if (arm->is_value) {
        size_t next = arm->pat_a, a, b, dots;
        while (tok_next_item(tv, &next, arm->pat_b, 1, &a, &b)) {
            Str before = text;
            str_init(&text);
            k->e->out = &text;
            if (before.len) { put(k->e, "cxxe_gpu::either("); put(k->e, before.data); put(k->e, ", [&] { return "); }
            for (dots = a; dots <= b && !tok_is(tv, dots, "..."); ++dots) {}
            if (dots < b && dots > a) {
                putf(k->e, "cxxe_gpu::both(cxxe_m%u >= (", id);
                put_expression(k, a, dots - 1);
                putf(k->e, "), [&] { return cxxe_m%u <= (", id);
                put_expression(k, dots + 1, b);
                put(k->e, "); })");
            } else {
                putf(k->e, "cxxe_m%u == (", id);
                put_expression(k, a, b);
                put(k->e, ")");
            }
            if (before.len) put(k->e, "; })");
            str_free(&before);
        }
    } else if (!arm->is_default) ir_die_at(k->e->ir, arm->pat_a, "a match in %s chooses a value: types are already known there", k->place);
    else str_put(&text, "true");
    k->e->out = out;
    if (arm->guard_a != TOK_NONE) put(k->e, arm->is_default ? "(" : "cxxe_gpu::both(");
    if (arm->guard_a == TOK_NONE || !arm->is_default) put(k->e, text.data);
    if (arm->guard_a != TOK_NONE) {
        if (!arm->is_default) put(k->e, ", [&] { return ");
        put_expression(k, arm->guard_a, arm->guard_b);
        put(k->e, arm->is_default ? ")" : "; })");
    }
    str_free(&text);
}

/* match on values: nested if_ for a statement, select for an expression. */
static void put_match(Kernel *k, const IRNode *node) {
    MatchArm *arms;
    size_t n = match_arms(k->e->ir, node, &arms), subject = (size_t)node->first_tok + 1, i, at, names = k->local_n, line = k->line;
    const unsigned id = ++k->e->unique;
    const int statement = node->aux != 0;
    int complete = n && arms[n - 1].is_default && arms[n - 1].guard_a == TOK_NONE;
    if (!statement && !complete) {
        check_exhaustive(k->e->ir, node, arms, n);
        for (i = 0; i < n; ++i) for (at = arms[i].pat_a; at <= arms[i].pat_b; ++at) if (tok_is(k->tv, at, "::")) complete = 1; /* all the values of an enum */
        if (!complete) ir_die_at(k->e->ir, node->first_tok, "this match needs a 'default': %s cannot throw an exception", k->place);
        complete = 2; /* the last case is what remains */
    }
    put(k->e, statement ? "{ " : "[&] { ");
    putf(k->e, "[[maybe_unused]] const auto cxxe_m%u = cxxe_gpu::refer(", id);
    put_expression(k, subject, (size_t)node->tok_a);
    put(k->e, "); ");
    if (node->name && *node->name && (size_t)node->tok_a != subject) {
        putf(k->e, "[[maybe_unused]] const auto& %s = cxxe_m%u; ", node->name, id);
        declare_local(k, node->name);
    }
    if (!statement) { put(k->e, "return "); k->line = 0; }
    for (i = 0; i < n; ++i) {
        const MatchArm *arm = &arms[i];
        const int always = i + 1 == n && complete && (complete == 2 || arm->guard_a == TOK_NONE);
        if (!always) {
            put(k->e, statement ? "cxxe_gpu::if_(" : "cxxe_gpu::select(");
            put_case(k, arm, id);
            put(k->e, statement ? ", [&] { " : ", ");
        }
        if (statement) {
            const size_t inner = k->local_n;
            for (at = arm->body_a; at <= arm->body_b; ++at) { at = put_statement(k, at, arm->body_b); put(k->e, " "); }
            k->local_n = inner;
        } else if (always) put_expression(k, arm->body_a, arm->body_b);
        else put_lambda(k, arm->body_a, arm->body_b);
        if (!always) put(k->e, statement ? (i + 1 < n ? "}, [&] { " : "}") : ", [&] { return ");
    }
    /* close what is open, from the inside */
    for (i = complete ? n - 1 : n; i-- > 0;) {
        if (statement) put(k->e, i + 1 < n ? " }); " : "); ");
        else put(k->e, "; })");
    }
    put(k->e, statement ? "}" : "; }()");
    k->line = line ? k->line ? k->line : line : 0;
    k->local_n = names;
    free(arms);
}

static void kernel_init(Kernel *k, Emit *e, int function) {
    memset(k, 0, sizeof(*k));
    k->e = e;
    k->tv = &e->ir->tokens;
    k->function = function;
    k->place = function ? "a @gpu function" : "a gpu for";
}

static void kernel_free(Kernel *k) {
    size_t i;
    for (i = 0; i < k->captured_n; ++i) { free(k->captured[i].source); free(k->captured[i].name); }
    free(k->captured);
    free((void *)k->locals);
}

/* ------------------------------------------------------------------------- */
/* gpu for                                                                    */
/* ------------------------------------------------------------------------- */

/* One header: for (T i = first; i < last; i += step) or for (T x : range). */
typedef struct {
    size_t open, close;
    LocalVar var;
    size_t limit, limit_b, step_a; /* of a counted loop */
    int inclusive, modified;
} Header;

/* Does the body change the variable `name`? */
static int is_modified(const TokenVec *tv, size_t a, size_t b, const char *name) {
    for (; a <= b; ++a)
        if (tok_is(tv, a, name) && !tok_is(tv, a - 1, ".") && (tok_is_assign_op(tv, a + 1) || tok_is(tv, a + 1, "++") || tok_is(tv, a + 1, "--") || tok_is(tv, a - 1, "++") || tok_is(tv, a - 1, "--"))) return 1;
    return 0;
}

static void read_header(const IR *ir, size_t word, Header *h) {
    static const char usage[] = "a gpu for is written 'gpu for (int i = first; i < last; ++i)' or 'gpu for (auto& x : range)'";
    const TokenVec *tv = &ir->tokens;
    size_t semi, second, n;
    LocalVar *vars;
    memset(h, 0, sizeof(*h));
    h->open = word + 2;
    h->close = tok_match(tv, h->open);
    semi = simple_end(tv, h->open + 1, h->close);
    n = local_variables(tv, h->open + 1, (semi < h->close ? semi : h->close) - 1, &vars);
    if (n != 1 || vars[0].init_a > vars[0].init_b || vars[0].binding || vars[0].pointer || (semi < h->close) == vars[0].range_for) ir_die_at(ir, word, "%s", usage);
    h->var = vars[0];
    free(vars);
    if (h->var.range_for) return;
    second = simple_end(tv, semi + 1, h->close);
    if (second >= h->close) ir_die_at(ir, word, "%s", usage);
    h->limit = loop_limit(ir, semi + 1, second - 1, tok_text(tv, h->var.name), &h->inclusive);
    if (h->limit == TOK_NONE) ir_die_at(ir, semi + 1, "%s", usage);
    h->limit_b = second - 1;
    h->step_a = second + 1;
}

/* The variable of loop a, in the version for the processor. */
static void put_host_variable(Emit *e, const Header *h, size_t a) {
    const TokenVec *tv = &e->ir->tokens;
    if (h->var.range_for) {
        emit_range(e, h->open + 1, h->var.name);
        putf(e, " = cxxe_data%zu[cxxe_k%zu]; ", a, a);
        return;
    }
    put(e, "[[maybe_unused]] ");
    emit_range(e, h->var.type_a, h->var.name);
    put(e, " = stde::detail::loop_value<");
    if (tok_is(tv, h->var.type_b, "auto")) put(e, "void"); else emit_range(e, h->var.type_a, h->var.type_b);
    putf(e, ">(cxxe_first%zu, cxxe_k%zu, cxxe_step%zu); ", a, a, a);
}

/* The same, in the version for the GPU. */
static void put_gpu_variable(Kernel *k, const Header *h, size_t a) {
    const TokenVec *tv = k->tv;
    size_t type_a = h->var.type_a;
    const int is_auto = tok_is(tv, h->var.type_b, "auto");
    while (tok_is(tv, type_a, "const")) type_a++;
    putf(k->e, "[[maybe_unused]] const auto %s = ", tok_text(tv, h->var.name));
    if (h->var.range_for) {
        if (h->var.reference || is_auto) put(k->e, h->var.reference ? "cxxe_gpu::refer(" : "cxxe_gpu::copy(");
        else { put(k->e, "cxxe_gpu::var<"); put_raw(k, type_a, h->var.type_b); put(k->e, ">("); }
        putf(k->e, "cxxe_range%zu[cxxe_k%zu.index_value()]); ", a, a);
        return;
    }
    if (h->modified) put(k->e, "cxxe_gpu::copy(");
    put(k->e, "cxxe_gpu::turn<");
    if (is_auto) putf(k->e, "std::decay_t<decltype(cxxe_first%zu)>", a); else put_raw(k, type_a, h->var.type_b);
    putf(k->e, ">(cxxe_k%zu)%s; ", a, h->modified ? ")" : "");
}

/* { bounds; run(source, axes, reductions, early, host, gpu, variables...); } */
void emit_gpu_for(Emit *e, const IRNode *node) {
    const IR *ir = e->ir;
    const TokenVec *tv = &ir->tokens;
    const size_t a = (size_t)node->tok_a, b = (size_t)node->tok_b;
    Header h[3];
    Kernel k;
    Str body, *out = e->out;
    size_t n = 0, i, j, word;
    int first;
    check_jumps(ir, a, b, "a gpu for");
    e->needs_gpu = 1;
    for (word = (size_t)node->first_tok; word < a; word = h[n - 1].close + 1) {
        if (n == 3) ir_die_at(ir, word, "a gpu for can have 3 levels at most");
        read_header(ir, word, &h[n]);
        for (i = 0; i < n; ++i)
            for (j = h[n].open; j < h[n].close; ++j)
                if (tok_is(tv, j, tok_text(tv, h[i].var.name)) && !tok_is(tv, j - 1, "."))
                    ir_die_at(ir, j, "the bounds of this loop cannot depend on '%s': the turns of both loops run at the same time", tok_text(tv, j));
        h[n].modified = is_modified(tv, a, b, tok_text(tv, h[n].var.name));
        ++n;
    }

    /* the version for the GPU first: it tells which variables are used */
    kernel_init(&k, e, 0);
    str_init(&body);
    e->out = &body;
    k.line = e->one_line ? 0 : tv->v[a].line;
    for (i = 0; i < n; ++i) { put_gpu_variable(&k, &h[i], i); declare_local(&k, tok_text(tv, h[i].var.name)); }
    if (k.line) { put(e, "\n"); put_line(e->out, ir->path ? ir->path : "", k.line); }
    put_statement(&k, a, b);
    e->out = out;

    put(e, "{ ");
    for (i = 0; i < n; ++i) {
        if (h[i].var.range_for) {
            putf(e, "auto&& cxxe_range%zu = ", i);
            emit_range(e, h[i].var.init_a, h[i].var.init_b);
            put(e, "; ");
            continue;
        }
        putf(e, "const auto cxxe_first%zu = ", i);
        emit_range(e, h[i].var.init_a, h[i].var.init_b);
        putf(e, "; const long long cxxe_step%zu = ", i);
        if (!put_step(e, h[i].step_a, h[i].close - 1, tok_text(tv, h[i].var.name)))
            ir_die_at(ir, h[i].step_a, "the variable of a gpu for changes by ++, --, += or -=");
        putf(e, "; const std::size_t cxxe_count%zu = stde::detail::loop_count(cxxe_first%zu, ", i, i);
        emit_range(e, h[i].limit, h[i].limit_b);
        putf(e, ", cxxe_step%zu, %s); ", i, h[i].inclusive ? "true" : "false");
    }
    putf(e, "stde::detail::gpu::run({__FILE__, __LINE__}, std::array<stde::detail::gpu::Axis, %zu>{", n);
    for (i = 0; i < n; ++i) {
        if (h[i].var.range_for) putf(e, "%sstde::detail::gpu::Axis{std::size(cxxe_range%zu)}", i ? ", " : "", i);
        else putf(e, "%sstde::detail::gpu::Axis{cxxe_count%zu, static_cast<long long>(cxxe_first%zu), cxxe_step%zu}", i ? ", " : "", i, i, i);
    }
    put(e, "}, std::make_tuple(");
    for (i = 0, first = 1; i < k.captured_n; ++i) {
        if (!k.captured[i].operation) continue;
        putf(e, "%sstde::detail::gpu::reduction<'%c'>(%s)", first ? "" : ", ", k.captured[i].operation, k.captured[i].source);
        first = 0;
    }
    putf(e, "), %s, ", k.early ? "true" : "false");

    /* the version for the processor: a part of the first loop */
    put(e, "[&](std::size_t cxxe_k0, const std::size_t cxxe_end");
    for (i = 0; i < k.captured_n; ++i) if (k.captured[i].operation) putf(e, ", auto& %s", k.captured[i].source);
    put(e, ") { ");
    for (i = 0; i < n; ++i) if (h[i].var.range_for) putf(e, "auto* const cxxe_data%zu = std::data(cxxe_range%zu); ", i, i);
    put(e, "for (; cxxe_k0 < cxxe_end; ++cxxe_k0) { ");
    put_host_variable(e, &h[0], 0);
    for (i = 1; i < n; ++i) {
        if (h[i].var.range_for) putf(e, "for (std::size_t cxxe_k%zu = 0; cxxe_k%zu < std::size(cxxe_range%zu); ++cxxe_k%zu) { ", i, i, i, i);
        else putf(e, "for (std::size_t cxxe_k%zu = 0; cxxe_k%zu < cxxe_count%zu; ++cxxe_k%zu) { ", i, i, i, i);
        put_host_variable(e, &h[i], i);
    }
    put_trivia(e, a);
    emit_range(e, a, b);
    for (i = 0; i < n; ++i) put(e, " }");
    put(e, " }, ");

    /* the version for the GPU, then the variables that it receives */
    put(e, "[](");
    for (i = 0; i < n; ++i) putf(e, "%s[[maybe_unused]] auto cxxe_k%zu", i ? ", " : "", i);
    for (i = 0; i < k.captured_n; ++i) if (k.captured[i].operation) putf(e, ", auto %s", k.captured[i].name);
    for (i = 0; i < n; ++i) if (h[i].var.range_for) putf(e, ", auto cxxe_range%zu", i);
    for (i = 0; i < k.captured_n; ++i) if (!k.captured[i].operation) putf(e, ", auto %s", k.captured[i].name);
    put(e, ") { namespace cxxe_gpu = stde::detail::gpu; ");
    put(e, body.data);
    put(e, " }");
    for (i = 0; i < n; ++i) if (h[i].var.range_for) putf(e, ", cxxe_range%zu", i);
    for (i = 0; i < k.captured_n; ++i) if (!k.captured[i].operation) putf(e, ", %s", k.captured[i].source);
    put(e, "); }");
    str_free(&body);
    kernel_free(&k);
}

/* ------------------------------------------------------------------------- */
/* @gpu                                                                       */
/* ------------------------------------------------------------------------- */

/* Type returned by the function, without the words that are not part of it. */
static char *result_type(Emit *e, const IRNode *fn) {
    static const char *const skipped[] = { "static", "inline", "constexpr", "extern", "consteval", NULL };
    const TokenVec *tv = &e->ir->tokens;
    size_t i = (size_t)fn->first_tok, open = (size_t)fn->tok_a, last = open - 1, close = tok_match(tv, open);
    Kernel k;
    Str text, *out = e->out;
    kernel_init(&k, e, 1);
    if (fn->kind == N_OPERATOR_FUNCTION) while (last > i && !tok_is(tv, last, "operator")) last--;
    while (i < last && (tok_is_any(tv, i, skipped) || tok_is(tv, i, "["))) i = tok_is(tv, i, "[") ? tok_match(tv, i) + 1 : i + 1;
    last--;
    if (tok_is(tv, i, "auto") && i == last) { /* auto f() -> T */
        for (i = close + 1; i < fn->tok_b && !tok_is(tv, i, "->"); ++i) {}
        if (!tok_is(tv, i, "->")) ir_die_at(e->ir, fn->first_tok, "a @gpu function must write the type that it returns");
        i++;
        last = (size_t)fn->tok_b - 1;
    }
    str_init(&text);
    e->out = &text;
    put_raw(&k, i, last);
    e->out = out;
    return str_take(&text);
}

/* inline auto f(Param<float> cxxe_x) { return call<float>(early, [&](auto cxxe_return) { body }); }
   An overload of the function: a call in a gpu for finds it because its
   arguments are not ordinary numbers. */
static char *gpu_version(Emit *e, const IRNode *fn) {
    const TokenVec *tv = &e->ir->tokens;
    size_t open = (size_t)fn->tok_a, brace = (size_t)fn->tok_b, close = tok_match(tv, brace), name = open - 1, i;
    int64_t c;
    Str text, body, *out = e->out;
    Kernel k;
    char *result = result_type(e, fn);
    int first = 1;
    kernel_init(&k, e, 1);
    k.result = result;
    if (fn->kind == N_OPERATOR_FUNCTION) while (!tok_is(tv, name, "operator")) name--;
    str_init(&text);
    str_init(&body);
    e->out = &text;
    put(e, "inline auto ");
    put_raw(&k, name, open - 1);
    put(e, "(");
    for (c = fn->first_child; c >= 0; c = e->ir->nodes[c].next_sibling) {
        const IRNode *p = &e->ir->nodes[c];
        size_t type_last = (size_t)p->last_tok, at;
        if (p->kind != N_PARAM_DECL) continue;
        for (at = (size_t)p->first_tok; at <= type_last; ++at) if (tok_is(tv, at, "=")) type_last = at - 1;
        for (at = type_last; at > p->first_tok && !(p->name && tok_is(tv, at, p->name)); --at) {}
        if (!p->name || !tok_is(tv, at, p->name)) ir_die_at(e->ir, p->first_tok, "a @gpu function must name its parameters");
        if (tok_is(tv, at - 1, "*") || at != type_last) ir_die_at(e->ir, at, "a @gpu function cannot receive a pointer: use a reference to a container, or std::span");
        putf(e, "%sstde::detail::gpu::Param<", first ? "" : ", ");
        put_raw(&k, (size_t)p->first_tok, at - 1);
        putf(e, "> cxxe_%s", p->name);
        if (!first && (p->flags & NF_PARAM_HAS_DEFAULT)) { put(e, " "); put_raw(&k, type_last + 1, (size_t)p->last_tok); }
        first = 0;
        e->out = &body;
        putf(e, "[[maybe_unused]] const auto %s = cxxe_gpu::received<", p->name);
        put_raw(&k, (size_t)p->first_tok, at - 1);
        putf(e, ">(cxxe_%s); ", p->name);
        e->out = &text;
        declare_local(&k, p->name);
    }
    for (i = brace; i + 1 < close; ++i) if (tok_is(tv, i + 1, ";")) k.last_statement = i + 1;
    if (tok_is(tv, close - 1, "}")) k.last_statement = 0; /* the function ends with a block */
    e->out = &body;
    for (i = brace; i + 1 < close;) { i = put_statement(&k, i + 1, close - 1); put(e, " "); }
    e->out = &text;
    putf(e, ") { namespace cxxe_gpu = stde::detail::gpu; return cxxe_gpu::call<%s>(%s, [&]([[maybe_unused]] const auto& cxxe_return) { ", result, k.early ? "true" : "false");
    put(e, body.data ? body.data : "");
    put(e, "}); } ");
    e->out = out;
    str_free(&body);
    kernel_free(&k);
    free(result);
    return str_take(&text);
}

void plan_gpu_functions(Emit *e) {
    const IR *ir = e->ir;
    size_t i;
    for (i = 0; i < ir->node_count; ++i) {
        const IRNode *fn = &ir->nodes[i];
        int64_t c;
        size_t params = 0;
        if (!(fn->flags & NF_GPU) || (fn->flags & NF_EXTERNAL_DECL)) continue;
        for (c = fn->first_child; c >= 0; c = ir->nodes[c].next_sibling) params += ir->nodes[c].kind == N_PARAM_DECL;
        if (!params) continue; /* it gives a constant: nothing to translate */
        e->needs_gpu = 1;
        add_insertion(e, (size_t)fn->first_tok, gpu_version(e, fn));
    }
}
