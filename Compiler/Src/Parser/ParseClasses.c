/*
 * Parser/ParseClasses.c
 *
 * Classes, structs, unions, enums and CXXE properties.
 */

#include "Core/Common.h"
#include "Parser/ParserInternal.h"
#include "Core/Memory.h"
#include "Ir/Ir.h"

void mark_access(IR *ir, int64_t node, uint32_t access) {
    ir->nodes[node].flags = (ir->nodes[node].flags & ~NF_ACCESS_MASK) | access;
}

/* ------------------------------------------------------------------------- */
/* Properties                                                                 */
/* ------------------------------------------------------------------------- */

int64_t property_child_kind(const IR *ir, const IRNode *prop, NodeKind kind) {
    int64_t c;
    for (c = prop->first_child; c >= 0; c = ir->nodes[c].next_sibling)
        if (ir->nodes[c].kind == kind) return c;
    return -1;
}

int property_has_get(const IR *ir, const IRNode *prop) { return property_child_kind(ir, prop, N_PROPERTY_GET) >= 0; }

int property_has_set(const IR *ir, const IRNode *prop) { return property_child_kind(ir, prop, N_PROPERTY_SET) >= 0; }

/* get { ... } or set { ... }. Returns its last token. */
static void parse_accessor(Parser *p, int64_t prop, size_t a, size_t close) {
    NodeKind kind = str_eq(pt(p, a), "get") ? N_PROPERTY_GET : N_PROPERTY_SET;
    int64_t n;
    if (property_child_kind(p->ir, &p->ir->nodes[prop], kind) >= 0)
        ir_die_at(p->ir, a, "property '%s' has more than one %s block", p->ir->nodes[prop].name, pt(p, a));
    n = ir_add_node(p->ir, kind, a, close, prop);
    node_set_name(p->ir, n, pt(p, a));
    p->ir->nodes[n].tok_a = p->ir->nodes[n].tok_b = a + 1;
    ir_add_child(p->ir, prop, n);
    if (close > a + 2) add_expr_nodes(p, n, a + 2, close - 1);
}

/* property name { get {...} set {...} }        backed by the field `name`
   property Type name { get {...} set {...} }   computed, no backing field */
size_t parse_property(Parser *p, size_t a, size_t b, const ClassScope *cls) {
    size_t brace = a + 1, close, name_i, i;
    int64_t prop;
    while (brace <= b && !str_eq(pt(p, brace), "{") && !str_eq(pt(p, brace), ";") && !str_eq(pt(p, brace), "=") && !str_eq(pt(p, brace), "(")) brace++;
    if (brace > b || !str_eq(pt(p, brace), "{")) return TOK_NONE;
    name_i = brace - 1;
    if (name_i <= a || !is_identifier(p, name_i)) return TOK_NONE;
    /* `property x{5};` is a C++ field whose type is called `property`. */
    if (str_eq(pt(p, brace + 1), "get") || str_eq(pt(p, brace + 1), "set")) { if (!str_eq(pt(p, brace + 2), "{")) return TOK_NONE; }
    else if (!str_eq(pt(p, brace + 1), "}") || str_eq(pt(p, brace + 2), ";")) return TOK_NONE;
    close = tok_match(&p->ir->tokens, brace);
    if (close == TOK_NONE || close > b) ir_die_at(p->ir, name_i, "unterminated property '%s'", pt(p, name_i));

    prop = ir_add_node(p->ir, N_PROPERTY, a, close, cls->node);
    node_set_name(p->ir, prop, pt(p, name_i));
    node_set_qualified_scope(p, prop, pt(p, name_i));
    node_set_value_range(p, prop, a, close);
    if (name_i > a + 1) {
        node_set_type_range(p, prop, a + 1, name_i - 1);
        p->ir->nodes[prop].flags |= NF_PROPERTY_COMPUTED;
    }
    mark_access(p->ir, prop, cls->access);
    ir_add_child(p->ir, cls->node, prop);
    parser_apply_pending(p, prop);
    for (i = brace + 1; i < close;) {
        size_t oc;
        if (!(str_eq(pt(p, i), "get") || str_eq(pt(p, i), "set")) || !str_eq(pt(p, i + 1), "{"))
            ir_die_at(p->ir, i, "expected a get or set block in property '%s'", pt(p, name_i));
        oc = find_matching(p, i + 1, close + 1);
        parse_accessor(p, prop, i, oc);
        i = oc + 1;
    }
    if (!property_has_get(p->ir, &p->ir->nodes[prop]) && !property_has_set(p->ir, &p->ir->nodes[prop]))
        ir_die_at(p->ir, name_i, "property '%s' must contain at least a get or set block", pt(p, name_i));
    return close;
}

/* A property that wraps a variable needs one with its name in the same
   class. */
static void validate_class_properties(const IR *ir, int64_t cls) {
    int64_t c, f;
    for (c = ir->nodes[cls].first_child; c >= 0; c = ir->nodes[c].next_sibling) {
        const IRNode *prop = &ir->nodes[c], *field = NULL;
        if (prop->kind != N_PROPERTY) continue;
        for (f = ir->nodes[cls].first_child; f >= 0; f = ir->nodes[f].next_sibling)
            if (ir->nodes[f].kind == N_FIELD_DECL && str_eq(ir->nodes[f].name, prop->name)) { field = &ir->nodes[f]; break; }
        if (prop->flags & NF_PROPERTY_COMPUTED) {
            if (field) ir_die_at(ir, prop->first_tok, "computed property '%s' has the same name as a variable; write 'property %s' without a type to wrap that variable", prop->name, prop->name);
            continue;
        }
        if (!field)
            ir_die_at(ir, prop->first_tok, "property '%s' must have a variable with the exact same name in the same type (or give it a type to make it a computed property: 'property int %s')", prop->name, prop->name);
        if (field->type && strstr(field->type, "static"))
            ir_die_at(ir, prop->first_tok, "property '%s' cannot wrap a static variable", prop->name);
    }
}

/* ------------------------------------------------------------------------- */
/* Classes                                                                    */
/* ------------------------------------------------------------------------- */

/* Declarators between a class/enum body and its `;`: `struct { } bits;` */
static size_t parse_trailing_declarators(Parser *p, size_t close, size_t b, int64_t parent, const ClassScope *outer, const char *type) {
    const TokenVec *tv = &p->ir->tokens;
    size_t end = find_stmt_end(p, close + 1, b + 1), next = close + 1, s, e;
    if (close + 1 > b) return close;
    if (!str_eq(pt(p, end), ";")) return close;
    if (end > close + 1) {
        while (tok_next_item(tv, &next, end - 1, 0, &s, &e)) {
            int64_t n = ir_add_node(p->ir, outer ? N_FIELD_DECL : N_VAR_DECL, s, e, parent);
            size_t name = s;
            while (name < e && !is_identifier(p, name)) name++;
            node_set_name(p->ir, n, pt(p, name));
            node_set_qualified_scope(p, n, pt(p, name));
            node_set_type(p->ir, n, type);
            node_set_value_range(p, n, s, e);
            if (outer) mark_access(p->ir, n, outer->access);
            ir_add_child(p->ir, parent, n);
        }
    }
    return end;
}

/* `typedef struct Tag { ... } Name, *Pointer;`: the names after the `}` are
   aliases of the class. */
static size_t parse_typedef_names(Parser *p, size_t close, size_t b, int64_t parent, const char *type) {
    size_t end = find_stmt_end(p, close + 1, b + 1), next = close + 1, s, e;
    if (close + 1 > b || !str_eq(pt(p, end), ";")) return close;
    while (end > close + 1 && tok_next_item(&p->ir->tokens, &next, end - 1, 0, &s, &e)) {
        int64_t n;
        size_t name = s;
        while (name < e && !is_identifier(p, name)) name++;
        if (!is_identifier(p, name) || str_eq(pt(p, name), type)) continue;
        n = ir_add_node(p->ir, N_TYPEDEF, s, e, parent);
        node_set_name(p->ir, n, pt(p, name));
        node_set_qualified_scope(p, n, pt(p, name));
        node_set_type(p->ir, n, type);
        ir_add_child(p->ir, parent, n);
    }
    return end;
}

/* class, struct or union: records the bases, then parses the members with
   parse_items. Returns TOK_NONE when `struct X` is only a type in a
   declaration. */
size_t parse_class(Parser *p, size_t a, size_t b, int64_t parent, const ClassScope *outer) {
    const TokenVec *tv = &p->ir->tokens;
    NodeKind kind = str_eq(pt(p, a), "class") ? N_CLASS : str_eq(pt(p, a), "struct") ? N_STRUCT : N_UNION;
    size_t i, name_i = TOK_NONE, brace = TOK_NONE, base_colon = TOK_NONE, close, end;
    int is_typedef = a > 0 && str_eq(pt(p, a - 1), "typedef");
    ClassScope scope;
    int64_t n;
    for (i = a + 1; i <= b; ++i) {
        const char *t = pt(p, i);
        if (str_eq(t, "{")) { brace = i; break; }
        if (str_eq(t, ";")) break;
        if (str_eq(t, "[")) { i = find_matching(p, i, b + 1); continue; }
        if (str_eq(t, "alignas") || str_eq(t, "__declspec") || str_eq(t, "__attribute__") || str_eq(t, "decltype")) {
            i = find_matching(p, i + 1, b + 1);
            continue;
        }
        if (str_eq(t, "<")) { size_t m = tok_template_close(tv, i, b); if (m == TOK_NONE) return TOK_NONE; i = m; continue; }
        if (base_colon != TOK_NONE) continue;
        if (str_eq(t, ":")) { base_colon = i; continue; }
        /* The name is the last identifier: `class API_EXPORT Name final`. */
        if (is_identifier(p, i)) { if (!(str_eq(t, "final") && name_i != TOK_NONE)) name_i = i; continue; }
        if (str_eq(t, "::")) continue;
        return TOK_NONE; /* `struct S* p`, `struct S f()`... */
    }
    if (brace == TOK_NONE) {
        if (i > b || name_i != a + 1 || i != a + 2) return TOK_NONE; /* not `struct X;` */
        n = ir_add_node(p->ir, kind, a, i, parent);
        node_set_name(p->ir, n, pt(p, name_i));
        node_set_qualified_scope(p, n, pt(p, name_i));
        node_set_value_range(p, n, a, i);
        p->ir->nodes[n].flags |= NF_FORWARD_DECL;
        ir_add_child(p->ir, parent, n);
        parser_apply_pending(p, n);
        return i;
    }
    close = find_matching(p, brace, b + 1);
    if (is_typedef && name_i == TOK_NONE && close < b && is_identifier(p, close + 1)) name_i = close + 1; /* typedef struct { ... } Name; */
    n = ir_add_node(p->ir, kind, a, close, parent);
    scope.node = n;
    scope.access = kind == N_CLASS ? NF_ACCESS_PRIVATE : NF_ACCESS_PUBLIC;
    scope.name = name_i != TOK_NONE ? pt(p, name_i) : "";
    mark_access(p->ir, n, outer ? outer->access : NF_ACCESS_PUBLIC);
    if (name_i != TOK_NONE) {
        node_set_name(p->ir, n, scope.name);
        node_set_qualified_scope(p, n, scope.name);
    }
    if (base_colon != TOK_NONE) node_set_type_range(p, n, base_colon + 1, brace - 1); /* base classes */
    node_set_value_range(p, n, a, close);
    p->ir->nodes[n].tok_b = brace;
    ir_add_child(p->ir, parent, n);
    parser_apply_pending(p, n);
    scope_push(p, scope.name);
    if (close > brace + 1) parse_items(p, brace + 1, close - 1, n, &scope);
    if (*scope.name) scope_pop(p);
    validate_class_properties(p->ir, n);
    if (is_typedef) return parse_typedef_names(p, close, b, parent, scope.name);
    end = parse_trailing_declarators(p, close, b, parent, outer, scope.name);
    return end;
}

/* ------------------------------------------------------------------------- */
/* Enums                                                                      */
/* ------------------------------------------------------------------------- */

/* Records the enumerators, for the introspection functions. */
size_t parse_enum(Parser *p, size_t a, size_t b, int64_t parent, const ClassScope *outer) {
    const TokenVec *tv = &p->ir->tokens;
    size_t i = a + 1, brace = TOK_NONE, name_i = TOK_NONE, close, next, s, e;
    int64_t en;
    int scoped = str_eq(pt(p, i), "class") || str_eq(pt(p, i), "struct");
    if (scoped) i++;
    for (; i <= b; ++i) {
        const char *t = pt(p, i);
        if (str_eq(t, "{")) { brace = i; break; }
        if (str_eq(t, ";")) return i; /* opaque declaration */
        if (str_eq(t, "[")) { i = find_matching(p, i, b + 1); continue; }
        if (is_identifier(p, i) && name_i == TOK_NONE) name_i = i;
        else if (str_eq(t, "(") || str_eq(t, "=") || str_eq(t, "*") || str_eq(t, "&")) return TOK_NONE;
    }
    if (brace == TOK_NONE) return TOK_NONE;
    close = find_matching(p, brace, b + 1);
    en = ir_add_node(p->ir, N_ENUM, a, close, parent);
    if (name_i != TOK_NONE) {
        node_set_name(p->ir, en, pt(p, name_i));
        node_set_qualified_scope(p, en, pt(p, name_i));
    }
    if (scoped) p->ir->nodes[en].flags |= NF_ENUM_SCOPED;
    mark_access(p->ir, en, outer ? outer->access : NF_ACCESS_PUBLIC);
    p->ir->nodes[en].tok_b = brace;
    ir_add_child(p->ir, parent, en);
    parser_apply_pending(p, en);
    next = brace + 1;
    while (close > brace + 1 && tok_next_item(tv, &next, close - 1, 1, &s, &e)) {
        int64_t v;
        /* Decorators (@deprecated...) in front of an enumerator. */
        if (str_eq(pt(p, s), "@")) parse_decorator_sequence(p, &s, e);
        while (s < e && pk(p, s) == TK_PP) s++;
        if (!tok_is_ident(tv, s)) continue;
        v = ir_add_node(p->ir, N_ENUMERATOR, s, e, en);
        node_set_name(p->ir, v, pt(p, s));
        node_set_value_range(p, v, s, e);
        ir_add_child(p->ir, en, v);
        parser_apply_pending(p, v);
    }
    return parse_trailing_declarators(p, close, b, parent, outer, p->ir->nodes[en].name);
}
