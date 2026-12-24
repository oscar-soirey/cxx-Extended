/*
 * Parser/ParseParallel.c
 *
 * Parallel constructs in the body of a function:
 *
 *   auto task = spawn compute(x);       task = spawn { ... };   spawn [a, &b] { ... }
 *   parallel { spawn f(); spawn g(); }  waits for the tasks started inside
 *   parallel for (...) ...
 *   gpu for (...) ...
 *   lock (mutex) { ... }
 *
 * spawn, parallel, gpu and lock stay ordinary names everywhere else: `lock(m);` is
 * a call, and `spawn f(x);` outside of a parallel block declares a variable.
 */

#include "Core/Common.h"
#include "Parser/ParserInternal.h"
#include "Core/Memory.h"
#include "Ir/Ir.h"
#include "Lexer/TokenNav.h"

/* Is token i directly in the statements of a `parallel { }`? Its spawns are
   then waited for by the block. Returns the node of the block or -1. */
static int64_t enclosing_parallel(const IR *ir, size_t i) {
    size_t k;
    for (k = ir->node_count; k-- > 0;) { /* the innermost one is the last */
        const IRNode *n = &ir->nodes[k];
        if (n->kind == N_PARALLEL && !(n->flags & NF_EXTERNAL_DECL) && n->first_tok < i && n->last_tok > i) return (int64_t)k;
    }
    return -1;
}

/* [](int a) { ... }(1) */
static int is_lambda_call(const TokenVec *tv, size_t i) {
    size_t j = tok_is(tv, i, "[") ? tok_match(tv, i) : TOK_NONE;
    if (j == TOK_NONE || !tok_is(tv, j + 1, "(")) return 0;
    j = tok_match(tv, j + 1);
    return j != TOK_NONE && (tok_is(tv, j + 1, "{") || tok_is(tv, j + 1, "->") || tok_is(tv, j + 1, "mutable") || tok_is(tv, j + 1, "noexcept"));
}

/* `statement`: nothing uses the result. It is then only a task inside a
   parallel block, which keeps it. */
int parse_spawn(Parser *p, int64_t parent, size_t i, size_t b, int statement) {
    const TokenVec *tv = &p->ir->tokens;
    size_t first = i + 1, last;
    int64_t group = statement ? enclosing_parallel(p->ir, i) : -1, n;
    int block = 0;
    if (first > b) return 0;
    if (tok_is(tv, first, "[") && tok_match(tv, first) != TOK_NONE && tok_is(tv, tok_match(tv, first) + 1, "{")) { /* explicit captures */
        block = 1;
        last = tok_match(tv, tok_match(tv, first) + 1);
    } else if (tok_is(tv, first, "{")) {
        block = 1;
        last = tok_match(tv, first);
    } else {
        /* spawn(x), spawn[i], spawn::x: names */
        if (!tok_is_ident(tv, first) && !tok_is(tv, first, "this") && !is_lambda_call(tv, first)) return 0;
        last = tok_expr_end(tv, first, b);
        if (!tok_is(tv, last, ")")) {
            if (group < 0 && statement) return 0;
            ir_die_at(p->ir, i, "'spawn' must be followed by a call or a block");
        }
    }
    if (last == TOK_NONE || last > b) ir_die_at(p->ir, i, "unterminated spawn");
    if (statement && group < 0) {
        if (!block) return 0; /* `spawn f(x);` declares f */
        if (tok_is(tv, last + 1, ";") && last == first + 1) return 0; /* `spawn {};` */
        ir_die_at(p->ir, i, "the task would be waited for right here: keep it in a variable, or write 'spawn' inside 'parallel { }'");
    }
    n = ir_add_node(p->ir, N_SPAWN, i, last, parent);
    p->ir->nodes[n].tok_a = first;
    p->ir->nodes[n].tok_b = last;
    p->ir->nodes[n].aux = group >= 0 ? (uint64_t)group : UINT64_MAX;
    ir_add_child(p->ir, parent, n);
    return 1;
}

/* Last token of the body of a `parallel for` or `gpu for` whose header ends
   before `body`. */
static size_t loop_body_end(Parser *p, size_t i, size_t body, size_t b) {
    const TokenVec *tv = &p->ir->tokens;
    if (tok_is(tv, body, "for") || tok_is(tv, body, "if") || tok_is(tv, body, "while") || tok_is(tv, body, "switch"))
        ir_die_at(p->ir, body, "write the body of a %s for between braces", tok_text(tv, i));
    return tok_is(tv, body, "{") ? tok_match(tv, body) : find_stmt_end(p, body, b + 1);
}

/* parallel { ... } and parallel for (...) ... */
int parse_parallel(Parser *p, int64_t parent, size_t i, size_t b) {
    const TokenVec *tv = &p->ir->tokens;
    size_t body = i + 1, last;
    int64_t n;
    if (tok_is(tv, i + 1, "for") && tok_is(tv, i + 2, "(")) {
        body = tok_match(tv, i + 2);
        if (body == TOK_NONE || body >= b) ir_die_at(p->ir, i, "unterminated parallel for");
        body++;
        last = loop_body_end(p, i, body, b);
        n = ir_add_node(p->ir, N_PARALLEL_FOR, i, last, parent);
    } else if (tok_is(tv, i + 1, "{")) {
        last = tok_match(tv, body);
        if (last == TOK_NONE || last > b) ir_die_at(p->ir, i, "unterminated parallel block");
        if (tok_is(tv, last + 1, ";") || last == body + 1) return 0; /* parallel{1}; creates an object */
        n = ir_add_node(p->ir, N_PARALLEL, i, last, parent);
    } else return 0;
    if (last == TOK_NONE || last > b) ir_die_at(p->ir, i, "unterminated parallel for");
    p->ir->nodes[n].tok_a = body;
    p->ir->nodes[n].tok_b = last;
    ir_add_child(p->ir, parent, n);
    return 1;
}

/* gpu for (...) body, or gpu for (...) gpu for (...) body. */
int parse_gpu_for(Parser *p, int64_t parent, size_t i, size_t b) {
    const TokenVec *tv = &p->ir->tokens;
    size_t body = i, last, k;
    int64_t n;
    if (!tok_is(tv, i + 1, "for") || !tok_is(tv, i + 2, "(")) return 0;
    for (k = 0; k < p->ir->node_count; ++k) {
        const IRNode *outer = &p->ir->nodes[k];
        if (outer->kind != N_GPU_FOR || (outer->flags & NF_EXTERNAL_DECL) || outer->first_tok >= i || outer->last_tok < i) continue;
        if (outer->tok_a > i) return 1; /* one of the headers of that loop */
        ir_die_at(p->ir, i, "a gpu for in another one must be its whole body: 'gpu for (...) gpu for (...) { }'. Otherwise write 'for'");
    }
    while (tok_is(tv, body, "gpu") && tok_is(tv, body + 1, "for") && tok_is(tv, body + 2, "(")) {
        body = tok_match(tv, body + 2);
        if (body == TOK_NONE || body >= b) ir_die_at(p->ir, i, "unterminated gpu for");
        body++;
    }
    last = loop_body_end(p, i, body, b);
    if (last == TOK_NONE || last > b) ir_die_at(p->ir, i, "unterminated gpu for");
    n = ir_add_node(p->ir, N_GPU_FOR, i, last, parent);
    p->ir->nodes[n].tok_a = body;
    p->ir->nodes[n].tok_b = last;
    ir_add_child(p->ir, parent, n);
    return 1;
}

/* lock (a, b) { ... }. Without a block after it, `lock(m)` is a call. */
int parse_lock(Parser *p, int64_t parent, size_t i, size_t b) {
    const TokenVec *tv = &p->ir->tokens;
    size_t close = tok_is(tv, i + 1, "(") ? tok_match(tv, i + 1) : TOK_NONE, last;
    int64_t n;
    if (close == TOK_NONE || close == i + 2 || !tok_is(tv, close + 1, "{")) return 0;
    last = tok_match(tv, close + 1);
    if (last == TOK_NONE || last > b) ir_die_at(p->ir, i, "unterminated lock block");
    n = ir_add_node(p->ir, N_LOCK, i, last, parent);
    p->ir->nodes[n].tok_a = close + 1;
    p->ir->nodes[n].tok_b = last;
    ir_add_child(p->ir, parent, n);
    return 1;
}
