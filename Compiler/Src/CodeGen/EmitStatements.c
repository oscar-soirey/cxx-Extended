/*
 * CodeGen/EmitStatements.c
 *
 * defer, null-safe access (?->), coalescing (??) and interpolated strings.
 */

#include "Core/Common.h"
#include "CodeGen/CodeGenInternal.h"
#include "Core/Memory.h"

/* ------------------------------------------------------------------------- */
/* defer                                                                      */
/* ------------------------------------------------------------------------- */

/* The body becomes a lambda run by a destructor: it cannot leave the function
   or an enclosing loop. */
void check_jumps(const IR *ir, size_t a, size_t b, const char *place) {
    const TokenVec *tv = &ir->tokens;
    size_t i, loop_end = 0;
    int continues = !strcmp(place, "a parallel for") || !strcmp(place, "a gpu for"); /* `continue` goes to its next turn */
    for (i = a; i <= b; ++i) {
        if (tok_is(tv, i, "for") || tok_is(tv, i, "while") || tok_is(tv, i, "do") || tok_is(tv, i, "switch")) {
            size_t j = i + 1;
            if (tok_is(tv, j, "(")) j = tok_match(tv, j) + 1;
            j = tok_is(tv, j, "{") ? tok_match(tv, j) : tok_expr_end(tv, j, b);
            if (j != TOK_NONE && j > loop_end) loop_end = j;
        } else if (tok_is(tv, i, "{") && i > a && (tok_is(tv, i - 1, ")") || tok_is(tv, i - 1, "mutable") || tok_is(tv, i - 1, "]"))) {
            /* a lambda body has its own return */
            size_t open = tok_is(tv, i - 1, ")") ? tok_match(tv, i - 1) : i;
            if (open != TOK_NONE && open > 0 && (tok_is(tv, open - 1, "]") || tok_is(tv, i - 1, "]"))) i = tok_match(tv, i);
        } else if (tok_is(tv, i, "return") || tok_is(tv, i, "goto") || tok_is(tv, i, "co_return") ||
                   ((tok_is(tv, i, "break") || (tok_is(tv, i, "continue") && !continues)) && i > loop_end))
            ir_die_at(ir, i, "'%s' cannot leave %s", tok_text(tv, i), place);
    }
}

/* auto cxxe_defer1 = stde::detail::on_scope_exit([&]() { ... }); */
void emit_defer(Emit *e, const IRNode *node) {
    size_t a = (size_t)node->tok_a, b = (size_t)node->tok_b;
    int block = tok_is(&e->ir->tokens, a, "{");
    check_jumps(e->ir, a, b, "a defer block");
    e->needs_runtime = 1;
    putf(e, "auto cxxe_defer%u = stde::detail::on_scope_exit([&]() ", ++e->unique);
    if (!block) put(e, "{ ");
    emit_range(e, a, b);
    put(e, block ? ");" : "; });");
}

/* ------------------------------------------------------------------------- */
/* a?->b?->c                                                                  */
/* ------------------------------------------------------------------------- */

/* Emits code whose first token comes right after a `?->`: its object is the
   lambda parameter cxxe_p. Property and get_member emitters write it
   themselves because they wrap the object in a call. */
static void emit_after_null_check(Emit *e, size_t a, size_t b) {
    size_t k;
    int prefixed = 0;
    for (k = 0; k < e->order_n; ++k) {
        const IRNode *n = &e->ir->nodes[e->order[k]];
        if (n->first_tok != a || n->last_tok > b) continue;
        prefixed = (n->flags & NF_PROPERTY_OP) || n->kind == N_GET_MEMBER;
        break;
    }
    if (!prefixed) put(e, "cxxe_p->");
    emit_range(e, a, b);
}

/* The next `?->` of the chain, outside of any bracket, or TOK_NONE. */
static size_t next_link(const TokenVec *tv, size_t i, size_t end) {
    for (; i <= end; ++i) {
        if (tok_is(tv, i, "?->")) return i;
        if (tok_is(tv, i, "(") || tok_is(tv, i, "[") || tok_is(tv, i, "{")) { i = tok_match(tv, i); if (i == TOK_NONE) break; }
    }
    return TOK_NONE;
}

/* a?->b?->c -> null_safe(a, [&](auto&& cxxe_p) { return null_safe(cxxe_p->b,
   [&](auto&& cxxe_p) { return cxxe_p->c; }); }) */
static void emit_link(Emit *e, size_t start, size_t link, size_t chain_end, size_t end, const char *helper) {
    const TokenVec *tv = &e->ir->tokens;
    size_t next = next_link(tv, link + 1, chain_end);
    putf(e, "stde::detail::%s(", next == TOK_NONE ? helper : !strcmp(helper, "null_safe_do") ? helper : "null_safe");
    if (start > 0 && tok_is(tv, start - 1, "?->")) emit_after_null_check(e, start, link - 1);
    else emit_range(e, start, link - 1);
    putf(e, ", %s(auto&& cxxe_p) -> decltype(auto) { return ", lambda_intro(e, link));
    if (next != TOK_NONE) emit_link(e, link + 1, next, chain_end, end, helper);
    else emit_after_null_check(e, link + 1, end);
    put(e, "; })");
}

/* The helper depends on what is done with the value: null_safe_do ignores
   it, null_safe gives a default one, null_safe_optional tells `??` that a
   link was null. */
void emit_null_safe(Emit *e, const IRNode *node, int optional_result) {
    const TokenVec *tv = &e->ir->tokens;
    size_t a = (size_t)node->first_tok, b = (size_t)node->last_tok, chain_end = b;
    int unused = node->aux || tok_is_statement(tv, a, b);
    if (node->aux) chain_end = tok_postfix_end(tv, (size_t)node->tok_a + 1, b);
    e->needs_runtime = 1;
    emit_link(e, a, (size_t)node->tok_a, chain_end, b, unused ? "null_safe_do" : optional_result ? "null_safe_optional" : "null_safe");
}

/* ------------------------------------------------------------------------- */
/* a ?? b                                                                     */
/* ------------------------------------------------------------------------- */

/* coalesce(a, [&]() { return b; }): b is a lambda, only called when it is
   needed. */
void emit_coalesce(Emit *e, const IRNode *node) {
    const TokenVec *tv = &e->ir->tokens;
    size_t op = (size_t)node->tok_a, a = (size_t)node->first_tok, i;
    const IRNode *chain = NULL;
    e->needs_runtime = 1;
    put(e, "stde::detail::coalesce(");
    /* In `p?->x ?? y`, y is used when a link of the chain is null: the chain
       must say so instead of producing a default value. */
    for (i = 0; i < e->order_n; ++i) {
        const IRNode *n = &e->ir->nodes[e->order[i]];
        if (n->kind == N_NULL_SAFE && n->first_tok == a && n->last_tok == op - 1) chain = n;
    }
    if (chain) emit_null_safe(e, chain, 1); else emit_range(e, a, op - 1);
    putf(e, ", %s() -> decltype(auto) { %s", lambda_intro(e, op), tok_is(tv, op + 1, "throw") ? "" : "return ");
    emit_range(e, op + 1, (size_t)node->last_tok);
    put(e, "; })");
}

/* ------------------------------------------------------------------------- */
/* $"text {expression:format}"                                                */
/* ------------------------------------------------------------------------- */

/* Literal text of a piece: `{{` and `}}` become single braces. */
static void put_piece(Emit *e, const char *s, size_t n) {
    size_t i;
    str_ch(e->out, '"');
    for (i = 0; i < n; ++i) {
        if (s[i] == '\\' && i + 1 < n) { str_ch(e->out, s[i++]); str_ch(e->out, s[i]); continue; }
        str_ch(e->out, s[i]);
        if ((s[i] == '{' || s[i] == '}') && i + 1 < n && s[i + 1] == s[i]) i++;
    }
    str_ch(e->out, '"');
}

/* The lexer has cut the string at its braces: `$"a {`, tokens of the
   expression, `:.2f} b {`, tokens, `} c"`. Each piece becomes an argument of
   stde::interpolate. */
void emit_interpolated_string(Emit *e, const IRNode *node) {
    const TokenVec *tv = &e->ir->tokens;
    size_t i = (size_t)node->first_tok, last = (size_t)node->last_tok, start, j;
    const char *t = tv->v[i].text;
    e->needs_runtime = 1;
    put(e, "stde::interpolate(");
    if (i == last) { /* no expression */
        put_piece(e, t + 2, strlen(t) - 3);
        put(e, ")");
        return;
    }
    put_piece(e, t + 2, strlen(t) - 3); /* $" ... { */
    while (i < last) {
        const char *spec, *text;
        int depth = 0;
        start = i + 1;
        for (j = start; j <= last; ++j) {
            uint32_t k = tv->v[j].kind;
            if (k == TK_INTERP_BEGIN) depth++;
            else if (k == TK_INTERP_END && depth) depth--;
            else if ((k == TK_INTERP_MID || k == TK_INTERP_END) && !depth) break;
        }
        if (j == start) ir_die_at(e->ir, j, "empty expression in an interpolated string");
        spec = tv->v[j].text; /* `} text {` or `:.2f} text {` */
        text = strchr(spec, '}');
        if (!text) ir_die_at(e->ir, j, "unterminated expression in an interpolated string");
        put(e, ", ");
        if (*spec == ':') put(e, "stde::format_value(");
        emit_range(e, start, j - 1);
        if (*spec == ':') { put(e, ", "); str_ch(e->out, '"'); str_putn(e->out, spec + 1, (size_t)(text - spec - 1)); put(e, "\")"); }
        put(e, ", ");
        put_piece(e, text + 1, strlen(text) - 2);
        i = j;
    }
    put(e, ")");
}
