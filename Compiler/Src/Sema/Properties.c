/*
 * Sema/Properties.c
 *
 * Finds every read and write of a property (see Properties.h).
 */

#include "Core/Common.h"
#include "Sema/Properties.h"
#include "Core/Memory.h"
#include "Lexer/TokenNav.h"
#include "Parser/ParserInternal.h"
#include "Sema/TypeLookup.h"

typedef enum { NOT_PROPERTY, KNOWN_PROPERTY, MAYBE_PROPERTY } Lookup;

/* Member `name` of cls: a property, something else, or unknown because a base
   class is not visible. */
static Lookup lookup_member(const IR *ir, int64_t cls, const char *name, int64_t *prop, int depth) {
    int64_t c, base;
    size_t next = 0;
    int other = 0;
    Lookup result = NOT_PROPERTY;
    for (c = ir->nodes[cls].first_child; c >= 0; c = ir->nodes[c].next_sibling) {
        const IRNode *m = &ir->nodes[c];
        if (!m->name || strcmp(m->name, name)) continue;
        if (m->kind == N_PROPERTY) { *prop = c; return KNOWN_PROPERTY; }
        if (m->kind == N_FIELD_DECL || m->kind == N_METHOD) other = 1;
    }
    if (other || depth > 16) return NOT_PROPERTY;
    while (next_base_class(ir, cls, &next, &base)) {
        Lookup r = base >= 0 ? lookup_member(ir, base, name, prop, depth + 1) : MAYBE_PROPERTY;
        if (r == KNOWN_PROPERTY) return r;
        if (r == MAYBE_PROPERTY) result = r;
    }
    return result;
}

/* Is s the name of a property of any class? A cheap test before looking for
   the type of the object. */
static int is_property_name(char *const *names, size_t n, const char *s) {
    size_t i;
    for (i = 0; i < n; ++i) if (!strcmp(names[i], s)) return 1;
    return 0;
}

/* `this->x` inside the accessors of x is the variable itself. */
static int is_own_storage(const IR *ir, int64_t body, size_t sep, const char *name) {
    if (body < 0 || (ir->nodes[body].kind != N_PROPERTY_GET && ir->nodes[body].kind != N_PROPERTY_SET)) return 0;
    return tok_is(&ir->tokens, sep - 1, "this") && !strcmp(ir->nodes[ir->nodes[body].parent].name, name);
}

/* `sep` is the `.` or `->` of a member access whose name is that of some
   property. Decides from the type of the object: a property, another member,
   or unknown, and then the C++ compiler chooses. */
static void add_access(IR *ir, size_t sep, char *const *names, size_t name_n) {
    const TokenVec *tv = &ir->tokens;
    size_t name = sep + 1, first, last, op = TOK_NONE;
    int64_t body, prop = -1, cls, n;
    Lookup found = MAYBE_PROPERTY;
    NodeKind kind = N_PROPERTY_ACCESS;
    int null_safe = tok_is(tv, sep, "?->"), in_function;
    if (!is_property_name(names, name_n, tok_text(tv, name))) return;
    body = enclosing_body(ir, sep);
    if (is_own_storage(ir, body, sep, tok_text(tv, name))) return;

    /* After `?->` the object is the temporary introduced by the null check. */
    first = null_safe ? name : tok_postfix_start(tv, sep - 1, 0);
    cls = receiver_class_of(ir, null_safe ? tok_postfix_start(tv, sep - 1, 0) : first, sep);
    if (cls >= 0) found = lookup_member(ir, cls, tok_text(tv, name), &prop, 0);
    if (found == NOT_PROPERTY) return;
    if (found == MAYBE_PROPERTY) {
        prop = -1;
        if (tok_is(tv, name + 1, "(")) return; /* most likely a method */
    }

    last = name;
    if (tok_is_assign_op(tv, name + 1) && !(first > 0 && tok_is(tv, first - 1, "*") && !null_safe &&
        (first < 2 || !(tok_is_ident(tv, first - 2) || tok_is(tv, first - 2, ")") || tok_is(tv, first - 2, "]"))))) {
        kind = N_ASSIGN_EXPR;
        op = name + 1;
        last = tok_expr_end(tv, op + 1, tv->n - 1);
    } else if (tok_is(tv, name + 1, "++") || tok_is(tv, name + 1, "--")) {
        kind = N_UNARY_EXPR;
        op = last = name + 1;
    } else if (first > 0 && !null_safe && (tok_is(tv, first - 1, "++") || tok_is(tv, first - 1, "--"))) {
        kind = N_UNARY_EXPR;
        op = --first;
    }
    in_function = body >= 0 && (ir->nodes[body].tok_b == UINT64_MAX || sep > ir->nodes[body].tok_b);
    if (body < 0) body = 0;
    n = ir_add_node(ir, kind, first, last, body);
    node_set_name(ir, n, op == TOK_NONE ? tok_text(tv, name) : tok_text(tv, op));
    if (prop >= 0) node_set_qualified(ir, n, ir->nodes[prop].qualified);
    ir->nodes[n].aux = prop >= 0 ? (uint64_t)prop : UINT64_MAX;
    ir->nodes[n].tok_a = sep;
    ir->nodes[n].tok_b = op == TOK_NONE ? UINT64_MAX : op;
    ir->nodes[n].flags |= NF_PROPERTY_OP | (in_function ? NF_IN_FUNCTION : 0);
    ir_add_child(ir, body, n);

    /* A property that wraps a variable and has no getter is read directly. */
    if (prop >= 0) {
        const IRNode *p = &ir->nodes[prop];
        int reads = kind != N_ASSIGN_EXPR || strcmp(tok_text(tv, op), "=") != 0;
        if (reads && (p->flags & NF_PROPERTY_COMPUTED) && !property_has_get(ir, p)) ir_die_at(ir, name, "property '%s' has no getter", p->name);
        if (kind != N_PROPERTY_ACCESS && !property_has_set(ir, p)) ir_die_at(ir, name, "property '%s' has no setter", p->name);
    }
}

/* Collects the names of all the properties, then examines each `.name` and
   `->name`. */
void resolve_properties(IR *ir) {
    char **names = NULL;
    size_t name_n = 0, i;
    for (i = 0; i < ir->node_count; ++i) {
        const IRNode *n = &ir->nodes[i];
        if (n->kind != N_PROPERTY || !n->name || is_property_name(names, name_n, n->name)) continue;
        names = (char **)xrealloc(names, (name_n + 1) * sizeof(*names));
        names[name_n++] = xstrdup0(n->name);
    }
    if (name_n) {
        for (i = 1; i + 1 < ir->tokens.n; ++i) {
            const TokenVec *tv = &ir->tokens;
            if (tv->v[i].kind != TK_PUNCT || tv->v[i + 1].kind != TK_IDENTIFIER) continue;
            if (tok_is(tv, i, ".") || tok_is(tv, i, "->") || tok_is(tv, i, "?->")) add_access(ir, i, names, name_n);
        }
    }
    for (i = 0; i < name_n; ++i) free(names[i]);
    free(names);
}
