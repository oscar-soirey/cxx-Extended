/*
 * Parser/ParseDecorators.c
 *
 * Decorator uses: @name, @ns::name<T>(args).
 */

#include "Core/Common.h"
#include "Parser/ParserInternal.h"
#include "Core/Memory.h"
#include "Ir/Ir.h"

static void parser_pending_push(Parser *p, int64_t id) {
    if (p->pending_decorator_n == p->pending_decorator_cap) {
        p->pending_decorator_cap = p->pending_decorator_cap ? p->pending_decorator_cap * 2 : 8;
        p->pending_decorators = (int64_t *)xrealloc(p->pending_decorators,
            p->pending_decorator_cap * sizeof(*p->pending_decorators));
    }
    p->pending_decorators[p->pending_decorator_n++] = id;
}

/* Attaches the decorators read so far to the declaration they precede. */
void parser_apply_pending(Parser *p, int64_t target) {
    size_t i;
    for (i = 0; i < p->pending_decorator_n; ++i) {
        int64_t d = p->pending_decorators[i];
        p->ir->nodes[d].aux = (uint64_t)target;
        if (p->ir->nodes[d].flags & NF_DECORATOR_GPU) p->ir->nodes[target].flags |= NF_GPU; /* also known by the files that include it */
        ir_add_child(p->ir, target, d);
    }
    p->pending_decorator_n = 0;
}

static void parse_decorator_template_args(Parser *p, int64_t parent, size_t open, size_t close) {
    int64_t tpl = ir_add_node(p->ir, N_DECORATOR_TEMPLATE, open, close, parent);
    size_t next = open + 1, s, e;
    node_set_name(p->ir, tpl, "template_args");
    node_set_value_range(p, tpl, open, close);
    ir_add_child(p->ir, parent, tpl);
    if (close <= open + 1) return;
    while (tok_next_item(&p->ir->tokens, &next, close - 1, 0, &s, &e)) {
        int64_t arg = ir_add_node(p->ir, N_DECORATOR_TEMPLATE_ARG, s, e, tpl);
        node_set_value_range(p, arg, s, e);
        ir_add_child(p->ir, tpl, arg);
    }
}

void parse_custom_decorator_template_decl(Parser *p, int64_t parent, size_t template_i, size_t template_close) {
    int64_t tpl = ir_add_node(p->ir, N_TEMPLATE, template_i, template_close, parent);
    size_t next = template_i + 2, s, e;
    node_set_value_range(p, tpl, template_i, template_close);
    ir_add_child(p->ir, parent, tpl);
    if (template_close <= next) return;
    while (tok_next_item(&p->ir->tokens, &next, template_close - 1, 0, &s, &e)) {
        NodeKind k = N_TEMPLATE_NON_TYPE_PARAM;
        size_t j, end = e;
        int64_t pn;
        if (str_eq(pt(p, s), "typename") || str_eq(pt(p, s), "class")) k = N_TEMPLATE_TYPE_PARAM;
        else if (str_eq(pt(p, s), "template")) k = N_TEMPLATE_TEMPLATE_PARAM;
        for (j = s; j <= e; ++j) if (str_eq(pt(p, j), "=")) { end = j - 1; break; }
        pn = ir_add_node(p->ir, k, s, e, tpl);
        for (j = end + 1; j-- > s;) if (is_identifier(p, j)) { node_set_name(p->ir, pn, pt(p, j)); break; }
        node_set_value_range(p, pn, s, e);
        if (k == N_TEMPLATE_TYPE_PARAM) node_set_type(p->ir, pn, pt(p, s));
        ir_add_child(p->ir, tpl, pn);
    }
}

/* Flags of a decorator that belongs to the language, 0 for a custom one. */
static uint32_t native_decorator_flags(const char *name) {
    if (str_eq(name, "register")) return NF_DECORATOR_NATIVE | NF_DECORATOR_REGISTER;
    if (str_eq(name, "exposed")) return NF_DECORATOR_NATIVE | NF_DECORATOR_EXPOSED;
    if (str_eq(name, "serializable")) return NF_DECORATOR_NATIVE | NF_DECORATOR_SERIALIZE;
    if (str_eq(name, "gpu")) return NF_DECORATOR_NATIVE | NF_DECORATOR_GPU;
    if (str_eq(name, "deprecated") || str_eq(name, "since") || str_eq(name, "experimental"))
        return NF_DECORATOR_NATIVE | NF_DECORATOR_LIFECYCLE;
    return 0;
}

/* @ns::name<T>(arguments). The decorator waits in p->pending_decorators for
   the declaration that follows. */
static size_t parse_one_decorator(Parser *p, size_t a, size_t b) {
    const TokenVec *tv = &p->ir->tokens;
    size_t first = a + 1, name_end, end, template_open = TOK_NONE, template_close = TOK_NONE;
    char *spelling, *qualified;
    int64_t n;
    if (first > b || !tok_is_word(tv, first)) ir_die_at(p->ir, a, "expected a decorator name after '@'");
    end = first;
    while (end + 2 <= b && str_eq(pt(p, end + 1), "::") && tok_is_word(tv, end + 2)) end += 2;
    name_end = end;
    if (end + 1 <= b && str_eq(pt(p, end + 1), "<")) {
        template_open = end + 1;
        template_close = tok_template_close(tv, template_open, b);
        if (template_close == TOK_NONE) ir_die_at(p->ir, template_open, "unterminated template arguments of decorator '%s'", pt(p, name_end));
        end = template_close;
    }
    if (end + 1 <= b && str_eq(pt(p, end + 1), "(")) {
        end = tok_match(tv, end + 1);
        if (end == TOK_NONE || end > b) ir_die_at(p->ir, a, "unterminated arguments of decorator '%s'", pt(p, name_end));
    }
    if (name_end > first) spelling = join_qualified(p, first, name_end);
    else spelling = xstrdup0(pt(p, first));
    qualified = scope_qualified(p, spelling);
    n = ir_add_node(p->ir, N_DECORATOR, a, end, -1);
    p->ir->nodes[n].aux = UINT64_MAX;
    p->ir->nodes[n].flags |= native_decorator_flags(spelling);
    node_set_name(p->ir, n, spelling);
    node_set_qualified(p->ir, n, qualified);
    node_set_value_range(p, n, a, end);
    if (template_open != TOK_NONE) parse_decorator_template_args(p, n, template_open, template_close);
    free(spelling);
    free(qualified);
    parser_pending_push(p, n);
    return end;
}

/* Several decorators in a row, up to the declaration. */
void parse_decorator_sequence(Parser *p, size_t *io_i, size_t b) {
    size_t i = *io_i;
    while (i <= b && str_eq(pt(p, i), "@")) i = parse_one_decorator(p, i, b) + 1;
    *io_i = i;
}
