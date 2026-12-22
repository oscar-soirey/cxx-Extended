/*
 * Parser/ParseCustomDecorators.c
 *
 * User-defined decorator declarations:
 *
 *   [template <...>] type @name[(parameters)] -> func(int a) { body }
 *   [template <...>] type @name[(parameters)] -> func(...)   { body }
 *
 * The declaration disappears from the generated C++; its body is expanded
 * around each function decorated with @name.
 */

#include "Core/Common.h"
#include "Parser/ParserInternal.h"
#include "Core/Memory.h"
#include "Core/StrBuf.h"
#include "Ir/Ir.h"

/* The `@` of a decorator declaration starting at a, or TOK_NONE. */
static size_t find_declaration_at(Parser *p, size_t a, size_t b) {
    static const char *const stop[] = { ";", "{", "}", "(", ")", "=", ",", NULL };
    const TokenVec *tv = &p->ir->tokens;
    size_t i;
    for (i = a; i <= b; ++i) {
        if (tok_is(tv, i, "@")) return i > a ? i : TOK_NONE;
        if (tok_is(tv, i, "decltype") && tok_is(tv, i + 1, "(")) { i = find_matching(p, i + 1, b + 1); continue; }
        if (tok_is(tv, i, "<")) { size_t m = tok_template_close(tv, i, b); if (m != TOK_NONE) i = m; continue; }
        if (tok_is_any(tv, i, stop) || pk(p, i) == TK_PP) return TOK_NONE;
    }
    return TOK_NONE;
}

/* result @name(parameters) -> func(target) { body }. Returns the last token,
   or TOK_NONE when a..b is something else. */
size_t parse_custom_decorator_decl(Parser *p, size_t a, size_t b, int64_t parent) {
    const TokenVec *tv = &p->ir->tokens;
    size_t at = find_declaration_at(p, a, b), name_i, params_open = TOK_NONE, params_close = TOK_NONE;
    size_t target_open, target_close, body_open, body_close = TOK_NONE, i;
    int64_t n, target;
    if (at == TOK_NONE) return TOK_NONE;
    name_i = at + 1;
    if (!is_identifier(p, name_i)) ir_die_at(p->ir, at, "expected a decorator name after '@'");
    i = name_i + 1;
    if (tok_is(tv, i, "(")) {
        params_open = i;
        params_close = find_matching(p, i, b + 1);
        i = params_close + 1;
    }
    if (!tok_is(tv, i, "->") || !tok_is(tv, i + 1, "func") || !tok_is(tv, i + 2, "("))
        ir_die_at(p->ir, at, "expected '-> func(...)' in the declaration of decorator '%s'", pt(p, name_i));
    target_open = i + 2;
    target_close = find_matching(p, target_open, b + 1);
    body_open = target_close + 1;
    if (!tok_is(tv, body_open, "{") || (body_close = tok_match(tv, body_open)) == TOK_NONE || body_close > b)
        ir_die_at(p->ir, at, "decorator '%s' needs a body", pt(p, name_i));

    n = ir_add_node(p->ir, N_CUSTOM_DECORATOR, a, body_close, parent);
    node_set_name(p->ir, n, pt(p, name_i));
    node_set_qualified_scope(p, n, pt(p, name_i));
    node_set_return_range(p, n, a, at - 1);
    node_set_value_range(p, n, a, body_close);
    p->ir->nodes[n].tok_b = body_open;
    ir_add_child(p->ir, parent, n);
    /* parse_template() has consumed `template <...>`: find it again just
       before the declaration. */
    if (a > 0 && (tok_is(tv, a - 1, ">") || tok_is(tv, a - 1, ">>"))) {
        size_t lt = tok_template_open(tv, a - 1, 0);
        if (lt != TOK_NONE && lt > 0 && tok_is(tv, lt - 1, "template")) {
            parse_custom_decorator_template_decl(p, n, lt - 1, a - 1);
            /* Keep the header in the node: it disappears with the decorator. */
            p->ir->nodes[n].first_tok = lt - 1;
            node_set_value_range(p, n, lt - 1, body_close);
        }
    }
    if (params_open != TOK_NONE && params_close > params_open + 1) parse_parameters(p, n, params_open + 1, params_close - 1);
    target = ir_add_node(p->ir, N_DECORATOR_TARGET, target_open - 1, target_close, n);
    node_set_name(p->ir, target, "func");
    node_set_value_range(p, target, target_open - 1, target_close);
    ir_add_child(p->ir, n, target);
    if (target_close == target_open + 2 && tok_is(tv, target_open + 1, "...")) p->ir->nodes[target].flags |= NF_DECORATOR_VARIADIC;
    else if (target_close > target_open + 1) parse_parameters(p, target, target_open + 1, target_close - 1);
    if (body_close > body_open + 1) add_expr_nodes(p, n, body_open + 1, body_close - 1);
    return body_close;
}
