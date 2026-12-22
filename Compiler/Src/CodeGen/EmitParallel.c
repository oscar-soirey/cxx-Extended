/*
 * CodeGen/EmitParallel.c
 *
 * spawn, parallel { }, parallel for and lock (see Parser/ParseParallel.c).
 * They become calls to <task>, which is included automatically.
 *
 *   spawn f(a, b)    ->  stde::spawn([&](auto&& x, auto&& y) { return f(x, y); }, a, b)
 *
 * The arguments are evaluated now and copied into the task, so that changing
 * `a` afterwards has no effect on it.
 */

#include "Core/Common.h"
#include "CodeGen/CodeGenInternal.h"
#include "Core/Memory.h"
#include "Sema/Safety.h"

/* ------------------------------------------------------------------------- */
/* Captures                                                                   */
/* ------------------------------------------------------------------------- */

/* Capture list of a task: everything by reference, except the variables of the
   enclosing `for` headers. They change, or disappear, at the next turn. */
static void put_captures(Emit *e, size_t a, size_t b) {
    const TokenVec *tv = &e->ir->tokens;
    int64_t body = enclosing_body(e->ir, a);
    size_t i = body >= 0 ? (size_t)e->ir->nodes[body].tok_b : a;
    put(e, "[&");
    for (; i < a; ++i) {
        size_t open = i + 1, close, end;
        LocalVar *vars;
        size_t n, k, header_end;
        if (!tok_is(tv, i, "for") || !tok_is(tv, open, "(")) continue;
        close = tok_match(tv, open);
        if (close == TOK_NONE) continue;
        end = tok_is(tv, close + 1, "{") ? tok_match(tv, close + 1) : tok_expr_end(tv, close + 1, tv->n - 1);
        if (end < a) continue; /* a loop that is already over */
        for (header_end = open + 1; header_end < close && !tok_is(tv, header_end, ";"); ++header_end) {}
        n = local_variables(tv, open + 1, header_end - 1, &vars);
        for (k = 0; k < n; ++k) {
            const char *name = tok_text(tv, vars[k].name);
            size_t use;
            if (vars[k].reference || vars[k].binding) continue; /* refers to something that lasts */
            for (use = a; use <= b && !tok_is(tv, use, name); ++use) {}
            if (use <= b) putf(e, ", %s", name);
        }
        free(vars);
    }
    put(e, "]");
}

/* ------------------------------------------------------------------------- */
/* spawn                                                                      */
/* ------------------------------------------------------------------------- */

/* The call a..b with its arguments replaced by the parameters of the lambda.
   Their source goes to `values`. */
static void emit_detached_call(Emit *e, size_t a, size_t b, Str *values, unsigned *count) {
    const TokenVec *tv = &e->ir->tokens;
    size_t open = tok_match(tv, b), next = open + 1, s, last, k;
    if (open <= a) ir_die_at(e->ir, a, "'spawn' must be followed by a call or a block");
    /* a call with named arguments: its own emitter knows their order */
    for (k = 0; k < e->order_n; ++k) {
        const IRNode *n = &e->ir->nodes[e->order[k]];
        if (n->kind != N_FUNC_CALL || n->last_tok != b || n->tok_a != open) continue;
        if (n->first_tok > a) emit_range(e, a, (size_t)n->first_tok - 1);
        e->detached = values;
        e->detached_n = 0;
        emit_named_call(e, n);
        *count = e->detached_n;
        e->detached = NULL;
        return;
    }
    emit_range(e, a, open - 1);
    put(e, "(");
    while (tok_next_item(tv, &next, b - 1, 1, &s, &last)) {
        char *text = range_text(e, s, last);
        if (*count) put(e, ", ");
        putf(e, "std::forward<decltype(cxxe_a%u)>(cxxe_a%u)", *count, *count);
        str_put(values, ", ");
        str_put(values, text);
        free(text);
        ++*count;
    }
    put(e, ")");
}

/* stde::spawn(lambda, arguments...). In a parallel block, the task is given
   to the group of the block. */
void emit_spawn(Emit *e, const IRNode *node) {
    const TokenVec *tv = &e->ir->tokens;
    size_t a = (size_t)node->tok_a, b = (size_t)node->tok_b;
    e->needs_tasks = 1;
    /* in a parallel block, the group keeps the task */
    if (node->aux != UINT64_MAX)
        putf(e, "[[maybe_unused]] const auto cxxe_guard%u = cxxe_group%u.add(", ++e->unique, (unsigned)e->ir->nodes[node->aux].first_tok);
    put(e, "stde::spawn(");
    if (tok_is(tv, a, "[") && tok_is(tv, tok_match(tv, a) + 1, "{")) { /* the captures are written */
        size_t close = tok_match(tv, a);
        emit_range(e, a, close);
        put(e, "() ");
        emit_range(e, close + 1, b);
    } else if (tok_is(tv, a, "{")) {
        put_captures(e, a, b);
        put(e, "() ");
        emit_range(e, a, b);
    } else {
        Str values, *saved_out = e->out, call;
        unsigned count = 0, k;
        str_init(&values);
        str_init(&call);
        e->out = &call;
        emit_detached_call(e, a, b, &values, &count);
        e->out = saved_out;
        put_captures(e, a, tok_match(tv, b));
        put(e, "(");
        for (k = 0; k < count; ++k) putf(e, "%sauto&& cxxe_a%u", k ? ", " : "", k);
        put(e, ") -> decltype(auto) { return ");
        put(e, call.data);
        put(e, "; }");
        if (values.data) put(e, values.data);
        str_free(&call);
        str_free(&values);
    }
    put(e, node->aux != UINT64_MAX ? "))" : ")");
    if (node->aux != UINT64_MAX && !tok_is(tv, b + 1, ";")) put(e, ";"); /* spawn { ... } */
}

/* ------------------------------------------------------------------------- */
/* parallel                                                                   */
/* ------------------------------------------------------------------------- */

/* The group is named after the first token of the block, so that the spawns
   inside, which know the node, can find it. */
void emit_parallel(Emit *e, const IRNode *node) {
    size_t a = (size_t)node->tok_a, b = (size_t)node->tok_b;
    unsigned id = (unsigned)node->first_tok; /* known by the spawns inside */
    check_jumps(e->ir, a, b, "a parallel block");
    e->needs_tasks = 1;
    putf(e, "{ stde::TaskGroup cxxe_group%u;", id);
    put_trivia(e, a + 1);
    emit_range(e, a + 1, b - 1);
    put_trivia(e, b);
    putf(e, "cxxe_group%u.wait(); }", id);
}

/* `i < last`: the other side of the comparison, and whether it is inclusive. */
static size_t loop_limit(const IR *ir, size_t a, size_t b, const char *name, int *inclusive) {
    const TokenVec *tv = &ir->tokens;
    if (!tok_is(tv, a, name) || a + 2 > b) return TOK_NONE;
    *inclusive = tok_is(tv, a + 1, "<=") || tok_is(tv, a + 1, ">=");
    if (!*inclusive && !tok_is(tv, a + 1, "<") && !tok_is(tv, a + 1, ">") && !tok_is(tv, a + 1, "!=")) return TOK_NONE;
    return a + 2;
}

/* `++i`, `i--`, `i += 2`: writes the step. */
static int put_step(Emit *e, size_t a, size_t b, const char *name) {
    const TokenVec *tv = &e->ir->tokens;
    if (b == a + 1 && (tok_is(tv, a, name) || tok_is(tv, b, name))) {
        size_t op = tok_is(tv, a, name) ? b : a;
        if (tok_is(tv, op, "++")) { put(e, "1"); return 1; }
        if (tok_is(tv, op, "--")) { put(e, "-1"); return 1; }
    }
    if (tok_is(tv, a, name) && a + 2 <= b && (tok_is(tv, a + 1, "+=") || tok_is(tv, a + 1, "-="))) {
        put(e, tok_is(tv, a + 1, "-=") ? "-(" : "(");
        emit_range(e, a + 2, b);
        put(e, ")");
        return 1;
    }
    return 0;
}

/* Body of the loop written by emit_counted_loop or emit_range_loop, and the
   end of what they opened. */
static void emit_loop_body(Emit *e, size_t a, size_t b) {
    put_trivia(e, a);
    emit_range(e, a, b);
    put(e, " } }); }");
}

/* for (T i = first; i < last; i += step) */
static void emit_counted_loop(Emit *e, const IRNode *node, size_t open, size_t semi, size_t close) {
    static const char usage[] = "a parallel for is written 'parallel for (int i = first; i < last; ++i)' or 'parallel for (auto& x : range)'";
    const IR *ir = e->ir;
    const TokenVec *tv = &ir->tokens;
    size_t second = semi + 1, limit, n;
    LocalVar *vars;
    const char *name;
    int inclusive = 0;
    while (second < close && !tok_is(tv, second, ";")) {
        size_t m = tok_match(tv, second);
        second = m != TOK_NONE && m > second ? m + 1 : second + 1;
    }
    n = local_variables(tv, open + 1, semi - 1, &vars);
    if (n != 1 || vars[0].init_a > vars[0].init_b || second >= close) ir_die_at(ir, node->first_tok, "%s", usage);
    name = tok_text(tv, vars[0].name);
    limit = loop_limit(ir, semi + 1, second - 1, name, &inclusive);
    if (limit == TOK_NONE) ir_die_at(ir, semi + 1, "%s", usage);
    put(e, "{ const auto cxxe_first = ");
    emit_range(e, vars[0].init_a, vars[0].init_b);
    put(e, "; const long long cxxe_step = ");
    if (!put_step(e, second + 1, close - 1, name)) ir_die_at(ir, second + 1, "%s", usage);
    put(e, "; stde::parallel_chunks(stde::detail::loop_count(cxxe_first, ");
    emit_range(e, limit, second - 1);
    putf(e, ", cxxe_step, %s), [&](std::size_t cxxe_k, std::size_t cxxe_end) { for (; cxxe_k < cxxe_end; ++cxxe_k) { ", inclusive ? "true" : "false");
    emit_range(e, vars[0].type_a, vars[0].name);
    put(e, " = stde::detail::loop_value<");
    if (tok_is(tv, vars[0].type_b, "auto")) put(e, "void"); else emit_range(e, vars[0].type_a, vars[0].type_b);
    put(e, ">(cxxe_first, cxxe_k, cxxe_step); ");
    free(vars);
}

/* for (T x : range) */
static void emit_range_loop(Emit *e, size_t open, size_t colon, size_t close) {
    put(e, "{ auto&& cxxe_range = ");
    emit_range(e, colon + 1, close - 1);
    put(e, "; const auto cxxe_begin = std::begin(cxxe_range); stde::parallel_chunks(static_cast<std::size_t>(std::distance(cxxe_begin, std::end(cxxe_range))), "
           "[&](std::size_t cxxe_k, std::size_t cxxe_end) { auto cxxe_it = std::next(cxxe_begin, static_cast<std::ptrdiff_t>(cxxe_k)); "
           "for (; cxxe_k < cxxe_end; ++cxxe_k, ++cxxe_it) { ");
    emit_range(e, open + 1, colon - 1);
    put(e, " = *cxxe_it; ");
}

/* Each thread receives a part of the turns, cxxe_k to cxxe_end, and runs
   them in an ordinary loop: `continue` works as usual. */
void emit_parallel_for(Emit *e, const IRNode *node) {
    const TokenVec *tv = &e->ir->tokens;
    size_t open = (size_t)node->first_tok + 2, close = (size_t)node->tok_a - 1, i;
    check_jumps(e->ir, (size_t)node->tok_a, (size_t)node->tok_b, "a parallel for");
    e->needs_tasks = 1;
    for (i = open + 1; i < close && !tok_is(tv, i, ";") && !tok_is(tv, i, ":"); ++i) {
        size_t m = tok_match(tv, i);
        if (m != TOK_NONE && m > i) i = m;
    }
    if (tok_is(tv, i, ":")) emit_range_loop(e, open, i, close);
    else emit_counted_loop(e, node, open, i, close);
    emit_loop_body(e, (size_t)node->tok_a, (size_t)node->tok_b);
}

/* ------------------------------------------------------------------------- */
/* lock                                                                       */
/* ------------------------------------------------------------------------- */

/* One std::scoped_lock for all the mutexes, in a block of its own. */
void emit_lock(Emit *e, const IRNode *node) {
    size_t open = (size_t)node->first_tok + 1;
    e->needs_runtime = 1; /* <mutex> */
    putf(e, "{ const std::scoped_lock cxxe_lock%u(", ++e->unique); /* no deadlock with several mutexes */
    emit_range(e, open + 1, (size_t)node->tok_a - 2);
    put(e, "); ");
    emit_range(e, (size_t)node->tok_a, (size_t)node->tok_b);
    put(e, " }");
}
