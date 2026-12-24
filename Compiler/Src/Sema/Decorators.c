/*
 * Sema/Decorators.c
 *
 * Meaning and validity of decorators (see Resolve.h).
 */

#include "Core/Common.h"
#include "Sema/Resolve.h"
#include "Core/Memory.h"
#include "Lexer/TokenNav.h"
#include "Parser/ParserInternal.h"
#include "Sema/TypeLookup.h"

int64_t nth_child(const IR *ir, const IRNode *n, NodeKind kind, size_t k) {
    int64_t c;
    for (c = n->first_child; c >= 0; c = ir->nodes[c].next_sibling)
        if (ir->nodes[c].kind == kind && k-- == 0) return c;
    return -1;
}

size_t count_children(const IR *ir, const IRNode *n, NodeKind kind) {
    size_t count = 0;
    int64_t c;
    for (c = n->first_child; c >= 0; c = ir->nodes[c].next_sibling) if (ir->nodes[c].kind == kind) count++;
    return count;
}

int64_t find_custom_decorator(const IR *ir, const IRNode *use) {
    /* qualified = scopes around the use + the name as written:
       A::B::deco is searched as A::B::deco, A::deco, deco. */
    const char *written = use->name, *qualified = use->qualified;
    size_t scope_len, i;
    if (!written || !qualified || strlen(qualified) < strlen(written)) return -1;
    scope_len = strlen(qualified) - strlen(written);
    for (;;) {
        Str candidate;
        str_init(&candidate);
        str_putn(&candidate, qualified, scope_len);
        str_put(&candidate, written);
        for (i = 0; i < ir->node_count; ++i) {
            const IRNode *cd = &ir->nodes[i];
            if (cd->kind == N_CUSTOM_DECORATOR && cd->qualified && !strcmp(cd->qualified, candidate.data)) {
                str_free(&candidate);
                return (int64_t)i;
            }
        }
        str_free(&candidate);
        if (!scope_len) return -1;
        scope_len -= 2; /* drop "::" then the scope name before it */
        while (scope_len && qualified[scope_len - 1] != ':') scope_len--;
    }
}

/* Is the node public, and every class around it? */
static int all_public(const IR *ir, int64_t node) {
    for (; node >= 0 && ir->nodes[node].parent >= 0; node = ir->nodes[node].parent)
        if (is_class_kind(ir->nodes[ir->nodes[node].parent].kind) && (ir->nodes[node].flags & NF_ACCESS_MASK) != NF_ACCESS_PUBLIC) return 0;
    return 1;
}

static int inside(const IR *ir, int64_t node, int (*test)(NodeKind)) {
    for (node = ir->nodes[node].parent; node >= 0; node = ir->nodes[node].parent) if (test(ir->nodes[node].kind)) return 1;
    return 0;
}

static int is_template(NodeKind k) { return k == N_TEMPLATE; }
static int is_code(NodeKind k) {
    return k == N_FUNCTION || k == N_METHOD || k == N_CONSTRUCTOR || k == N_DESTRUCTOR || k == N_OPERATOR_FUNCTION ||
           k == N_PROPERTY_GET || k == N_PROPERTY_SET;
}

/* @register: a complete, named, public type, outside of functions and
   templates. */
static void check_register(const IR *ir, const IRNode *d, int64_t target) {
    const IRNode *t = &ir->nodes[target];
    if (!is_class_kind(t->kind) && t->kind != N_ENUM)
        ir_die_at(ir, t->first_tok, "@register can only be applied to a class, struct, union, or enum");
    if (!t->name || !*t->name) ir_die_at(ir, t->first_tok, "@register requires a named %s", t->kind == N_ENUM ? "enum" : "type");
    if (t->flags & NF_FORWARD_DECL) ir_die_at(ir, d->first_tok, "@register must be written on the definition of '%s', not on a forward declaration", t->name);
    if (inside(ir, target, is_template)) ir_die_at(ir, d->first_tok, "@register cannot be applied to the template '%s'", t->name);
    if (inside(ir, target, is_code)) ir_die_at(ir, d->first_tok, "@register cannot be applied to '%s': it is local to a function", t->name);
    if (!all_public(ir, target)) ir_die_at(ir, d->first_tok, "@register requires '%s' to be public in its enclosing class", t->name);
}

/* @exposed: a public member. */
static void check_exposed(const IR *ir, const IRNode *t) {
    if (t->kind != N_FIELD_DECL && t->kind != N_METHOD && t->kind != N_OPERATOR_FUNCTION && t->kind != N_PROPERTY)
        ir_die_at(ir, t->first_tok, "@exposed can only be applied to a public member variable, property or method");
    if ((t->flags & NF_ACCESS_MASK) != NF_ACCESS_PUBLIC)
        ir_die_at(ir, t->first_tok, "@exposed member '%s' must be public", t->name ? t->name : "<unnamed>");
}

/* First and last token of the decorator's parenthesised arguments. */
static int argument_range(const IR *ir, const IRNode *d, size_t *a, size_t *b) {
    const TokenVec *tv = &ir->tokens;
    size_t close = (size_t)d->last_tok, open;
    if (!tok_is(tv, close, ")")) return 0;
    open = tok_match(tv, close);
    if (open == TOK_NONE || open + 1 >= close) return 0;
    *a = open + 1;
    *b = close - 1;
    return 1;
}

int decorator_argument(const IR *ir, const IRNode *use, const IRNode *param, size_t index, size_t *a, size_t *b) {
    const TokenVec *tv = &ir->tokens;
    size_t first, last, next, s, e, k = 0;
    if (!argument_range(ir, use, &first, &last)) return 0;
    for (next = first; tok_next_item(tv, &next, last, 1, &s, &e); ++k) {
        int named = tok_is_ident(tv, s) && tok_is(tv, s + 1, "=");
        if (named ? !str_eq(param->name, tok_text(tv, s)) : k != index) continue;
        *a = named ? s + 2 : s;
        *b = e;
        return 1;
    }
    return 0;
}

/* Number and names of the arguments given to a custom decorator. */
static void check_arguments(const IR *ir, const IRNode *d, const IRNode *cd) {
    const TokenVec *tv = &ir->tokens;
    size_t params = count_children(ir, cd, N_PARAM_DECL), args = 0, k, a, b, s, e;
    int named = 0;
    if (argument_range(ir, d, &a, &b)) {
        size_t next = a;
        for (; tok_next_item(tv, &next, b, 1, &s, &e); ++args) {
            size_t x, y;
            if (!tok_is_ident(tv, s) || !tok_is(tv, s + 1, "=")) {
                if (named) ir_die_at(ir, s, "positional argument after a named one");
                continue;
            }
            named = 1;
            for (k = 0; k < params && !str_eq(ir->nodes[nth_child(ir, cd, N_PARAM_DECL, k)].name, tok_text(tv, s)); ++k) {}
            if (k == params) ir_die_at(ir, s, "decorator '%s' has no parameter named '%s'", d->name, tok_text(tv, s));
            if (decorator_argument(ir, d, &ir->nodes[nth_child(ir, cd, N_PARAM_DECL, k)], k, &x, &y) && x != s + 2)
                ir_die_at(ir, s, "argument '%s' is given twice", tok_text(tv, s));
        }
    }
    for (k = 0; k < params && args <= params; ++k) {
        const IRNode *param = &ir->nodes[nth_child(ir, cd, N_PARAM_DECL, k)];
        if ((param->flags & NF_PARAM_HAS_DEFAULT) || decorator_argument(ir, d, param, k, &a, &b)) continue;
        if (named) ir_die_at(ir, d->first_tok, "missing argument '%s' of decorator '%s'", param->name, d->name);
        break;
    }
    if (args > params || k < params) ir_die_at(ir, d->first_tok, "decorator '%s' expects %zu argument(s), got %zu", d->name, params, args);
}

/* @deprecated, @since, @experimental: their argument and what they are
   written on. */
static void check_lifecycle(const IR *ir, const IRNode *d, const IRNode *t) {
    size_t a, b, i;
    int since = str_eq(d->name, "since");
    if (argument_range(ir, d, &a, &b)) {
        for (i = a; i <= b; ++i)
            if (ir->tokens.v[i].kind != TK_STRING) ir_die_at(ir, i, "@%s expects a string literal", d->name);
    } else if (since) ir_die_at(ir, d->first_tok, "@since expects a version: @since(\"1.2\")");
    switch (t->kind) {
    case N_FUNCTION: case N_METHOD: case N_CONSTRUCTOR: case N_OPERATOR_FUNCTION: case N_CLASS: case N_STRUCT: case N_UNION:
    case N_ENUM: case N_ENUMERATOR: case N_FIELD_DECL: case N_VAR_DECL: case N_PROPERTY: case N_TYPEDEF:
        return;
    case N_USING_DECL:
        if (t->type && *t->type) return;
        break;
    default:
        if (since) return;
    }
    ir_die_at(ir, d->first_tok, "@%s cannot be applied to this declaration", d->name);
}

/* @gpu: a function whose body is known, and that depends on nothing else. */
static void check_gpu(const IR *ir, const IRNode *d, const IRNode *fn) {
    int64_t p = fn->parent, c;
    if (fn->kind == N_METHOD || (fn->kind == N_OPERATOR_FUNCTION && p >= 0 && (ir->nodes[p].kind == N_CLASS || ir->nodes[p].kind == N_STRUCT || ir->nodes[p].kind == N_UNION)))
        ir_die_at(ir, d->first_tok, "@gpu cannot be applied to a method: write a function that receives the object");
    if ((fn->kind != N_FUNCTION && fn->kind != N_OPERATOR_FUNCTION) || fn->tok_b == UINT64_MAX)
        ir_die_at(ir, d->first_tok, "@gpu can only be applied to a function with its body");
    if (p >= 0 && ir->nodes[p].kind == N_TEMPLATE) ir_die_at(ir, d->first_tok, "@gpu cannot be applied to a template: write one function for each type");
    for (c = fn->first_child; c >= 0; c = ir->nodes[c].next_sibling)
        if (ir->nodes[c].kind == N_DECORATOR && !(ir->nodes[c].flags & NF_DECORATOR_NATIVE))
            ir_die_at(ir, ir->nodes[c].first_tok, "a @gpu function cannot have another decorator: it would not run on the GPU");
}

/* Whitespace-insensitive comparison of two types. */
static int same_type(const char *a, const char *b) {
    a = a ? a : "";
    b = b ? b : "";
    for (;;) {
        while (isspace((unsigned char)*a)) a++;
        while (isspace((unsigned char)*b)) b++;
        if (*a != *b) return 0;
        if (!*a) return 1;
        a++;
        b++;
    }
}

/* A custom decorator needs a function with a body, whose signature fits its
   `func(...)`. */
static void check_custom(const IR *ir, const IRNode *d, const IRNode *cd, const IRNode *fn) {
    const char *name = d->name;
    int64_t tpl = nth_child(ir, d, N_DECORATOR_TEMPLATE, 0), decl_tpl = nth_child(ir, cd, N_TEMPLATE, 0), target;
    size_t given = tpl >= 0 ? count_children(ir, &ir->nodes[tpl], N_DECORATOR_TEMPLATE_ARG) : 0, expected = 0, k;
    if ((fn->kind != N_FUNCTION && fn->kind != N_METHOD) || fn->tok_b == UINT64_MAX)
        ir_die_at(ir, d->first_tok, "custom decorator '%s' can only be applied to a function or method with a body", name);
    if (decl_tpl >= 0) {
        int64_t c;
        for (c = ir->nodes[decl_tpl].first_child; c >= 0; c = ir->nodes[c].next_sibling) expected++;
    }
    if (given != expected) {
        if (!expected) ir_die_at(ir, d->first_tok, "custom decorator '%s' is not templated but received %zu template argument(s)", name, given);
        ir_die_at(ir, d->first_tok, "custom decorator '%s' expects %zu template argument(s), got %zu", name, expected, given);
    }
    check_arguments(ir, d, cd);
    target = nth_child(ir, cd, N_DECORATOR_TARGET, 0);
    if (target < 0 || (ir->nodes[target].flags & NF_DECORATOR_VARIADIC)) return;
    /* A fixed func(int a) signature must match the decorated function. */
    expected = count_children(ir, &ir->nodes[target], N_PARAM_DECL);
    given = count_children(ir, fn, N_PARAM_DECL);
    if (expected != given)
        ir_die_at(ir, d->first_tok, "custom decorator '%s' expects %zu function parameter(s), but decorated function '%s' has %zu", name, expected, fn->name, given);
    for (k = 0; k < given; ++k) {
        const IRNode *want = &ir->nodes[nth_child(ir, &ir->nodes[target], N_PARAM_DECL, k)], *have = &ir->nodes[nth_child(ir, fn, N_PARAM_DECL, k)];
        if (!same_type(want->type, have->type))
            ir_die_at(ir, d->first_tok, "custom decorator '%s' expects parameter %zu of type '%s', but decorated function '%s' has type '%s'",
                      name, k + 1, want->type, fn->name, have->type);
    }
}

/* d->aux is the declaration the decorator is written on. */
void resolve_decorators(IR *ir) {
    size_t i;
    for (i = 0; i < ir->node_count; ++i) {
        IRNode *d = &ir->nodes[i], *target;
        if (d->kind != N_DECORATOR || d->aux >= ir->node_count || (d->flags & NF_EXTERNAL_DECL)) continue;
        target = &ir->nodes[d->aux];
        if (d->flags & NF_DECORATOR_REGISTER) { check_register(ir, d, (int64_t)d->aux); target->flags |= NF_REGISTERED; }
        else if (d->flags & NF_DECORATOR_EXPOSED) { check_exposed(ir, target); target->flags |= NF_EXPOSED; }
        else if (d->flags & NF_DECORATOR_LIFECYCLE) check_lifecycle(ir, d, target);
        else if (d->flags & NF_DECORATOR_GPU) check_gpu(ir, d, target);
        else if (d->flags & NF_DECORATOR_SERIALIZE) {
            if ((target->kind != N_CLASS && target->kind != N_STRUCT) || (target->flags & NF_FORWARD_DECL))
                ir_die_at(ir, d->first_tok, "@serializable can only be applied to the definition of a class or struct");
            target->flags |= NF_SERIALIZABLE;
        } else {
            int64_t cd = find_custom_decorator(ir, d);
            if (cd < 0) ir_die_at(ir, d->first_tok, "unknown decorator '%s'", d->name);
            d->flags |= NF_DECORATOR_CUSTOM;
            d->tok_a = (uint64_t)cd;
            node_set_resolved(ir, (int64_t)i, ir->nodes[cd].qualified);
            check_custom(ir, d, &ir->nodes[cd], target);
        }
    }
}
