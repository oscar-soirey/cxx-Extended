/*
 * Parser/ParseTry.c
 *
 * `try` in front of an expression gives its value, or returns its error from
 * the function:
 *
 *   auto text = try read(path);     x = try f();     return try f();     try f();
 *
 * It must be the whole value of a statement, because the return is written
 * before it (CodeGen/EmitTry.c). `try {` keeps its C++ meaning.
 */

#include "Core/Common.h"
#include "Parser/ParserInternal.h"
#include "Ir/Ir.h"
#include "Lexer/TokenNav.h"

/* First token of the statement that contains i, which must not be inside
   another expression. */
static size_t start_of_statement(const Parser *p, size_t i) {
    static const char *const list_after[] = { "=", "(", ",", "return", "{", "[", "<<", "+", NULL };
    const TokenVec *tv = &p->ir->tokens;
    size_t start = i;
    while (i-- > 0) {
        size_t m = tok_match(tv, i);
        if (tok_is(tv, i, ";") || tok_is(tv, i, "else") || tok_is(tv, i, "do") || tv->v[i].kind == TK_PP) break;
        if (tok_is(tv, i, "{")) {
            if (i > 0 && (tok_is_any(tv, i - 1, list_after) || tok_is_ident(tv, i - 1)) && !tok_is(tv, i - 1, "{")) return TOK_NONE;
            break;
        }
        if (tok_is(tv, i, "(") || tok_is(tv, i, "[")) return TOK_NONE;
        if (tok_is(tv, i, "}")) {
            if (tok_is(tv, i + 1, ".") || tok_is(tv, i + 1, "=")) { i = m; start = i; continue; }
            break;
        }
        if (tok_is(tv, i, ":")) break;
        if (tok_is(tv, i, ")") && m != TOK_NONE && m > 0 && (tok_is(tv, m - 1, "if") || tok_is(tv, m - 1, "for") || tok_is(tv, m - 1, "while"))) break;
        if (m != TOK_NONE && m < i) i = m;
        start = i;
    }
    return start;
}

int parse_try(Parser *p, int64_t parent, size_t i, size_t b) {
    const TokenVec *tv = &p->ir->tokens;
    size_t start, last;
    int64_t n;
    if (i >= b || tok_is(tv, i + 1, "{") || tok_is(tv, i + 1, ":") || tv->v[i + 1].kind == TK_PP) return 0;
    if (tok_is_word(tv, i + 1) && tok_is(tv, i + 2, "{")) return 0; /* try MACRO { */
    start = start_of_statement(p, i);
    last = tok_expr_end(tv, i + 1, b);
    if (start == TOK_NONE || !tok_is(tv, last + 1, ";") ||
        !(start == i || (start == i - 1 && tok_is(tv, start, "return")) || tok_is_assign_op(tv, i - 1)))
        ir_die_at(p->ir, i, "'try' must be the whole value of a statement: 'auto x = try f();', 'x = try f();', 'return try f();' or 'try f();'");
    n = ir_add_node(p->ir, N_TRY, start, last + 1, parent);
    p->ir->nodes[n].tok_a = i;
    p->ir->nodes[n].tok_b = last;
    ir_add_child(p->ir, parent, n);
    n = ir_add_node(p->ir, N_TRY_VALUE, i, last, parent);
    ir_add_child(p->ir, parent, n);
    return 1;
}
