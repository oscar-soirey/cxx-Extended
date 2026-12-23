/*
 * Parser/Parser.c
 *
 * Declaration dispatcher (namespace scope and class bodies) and the
 * parse_source entry point.
 */

#include "Core/Common.h"
#include "Parser/Parser.h"
#include "Core/Memory.h"
#include "Ir/Ir.h"
#include "Lexer/Token.h"
#include "Parser/ParserInternal.h"

static int64_t add_range_node(Parser *p, NodeKind kind, size_t a, size_t b, int64_t parent) {
    int64_t n = ir_add_node(p->ir, kind, a, b, parent);
    node_set_value_range(p, n, a, b);
    ir_add_child(p->ir, parent, n);
    return n;
}

/* `template <...>` prefixes exactly one declaration: that declaration is
   parsed as a child so its members, properties and parameters are visible. */
static size_t parse_template(Parser *p, size_t a, size_t b, int64_t parent, ClassScope *cls) {
    size_t close = tok_template_close(&p->ir->tokens, a + 1, b), decl, before;
    int64_t n;
    if (close == TOK_NONE || close >= b) return TOK_NONE;
    decl = close + 1;
    /* constraint: template <class T> requires Expr<T> decl */
    if (str_eq(pt(p, decl), "requires")) {
        size_t j = decl + 1;
        for (;;) {
            if (str_eq(pt(p, j), "requires")) {
                j++;
                if (str_eq(pt(p, j), "(")) j = find_matching(p, j, b + 1) + 1;
                if (str_eq(pt(p, j), "{")) j = find_matching(p, j, b + 1) + 1;
            } else if (str_eq(pt(p, j), "(")) j = find_matching(p, j, b + 1) + 1;
            else {
                size_t lt;
                while (j + 1 < b && str_eq(pt(p, j + 1), "::")) j += 2;
                lt = tok_template_close(&p->ir->tokens, j + 1, b);
                j = lt != TOK_NONE ? lt + 1 : j + 1;
                while (j + 1 < b && str_eq(pt(p, j), "::")) j += 2;
            }
            if (j < b && (str_eq(pt(p, j), "&&") || str_eq(pt(p, j), "||"))) { j++; continue; }
            break;
        }
        if (j > b) return TOK_NONE;
        decl = j;
    }
    n = ir_add_node(p->ir, N_TEMPLATE, a, b, parent);
    ir_add_child(p->ir, parent, n);
    before = p->i;
    p->i = TOK_NONE;
    {
        /* One item only: parse_items stops after the first when p->i asks so. */
        size_t end;
        p->i = decl;
        parse_items(p, decl, b, n, cls);
        end = p->i;
        p->i = before;
        p->ir->nodes[n].last_tok = end;
        return end;
    }
}

/* Also `namespace a::b { }`, which opens two scopes, and `namespace a = b;`. */
static size_t parse_namespace(Parser *p, size_t a, size_t b, int64_t parent) {
    size_t i = a + 1, brace, close, pushed = 0;
    int64_t n;
    while (i <= b && !str_eq(pt(p, i), "{") && !str_eq(pt(p, i), ";") && !str_eq(pt(p, i), "=")) i++;
    if (!str_eq(pt(p, i), "{")) { /* namespace alias */
        size_t e = find_stmt_end(p, a, b + 1);
        n = add_range_node(p, N_NAMESPACE_ALIAS, a, e, parent);
        if (is_identifier(p, a + 1)) node_set_name(p->ir, n, pt(p, a + 1));
        return e;
    }
    brace = i;
    close = find_matching(p, brace, b + 1);
    n = add_range_node(p, N_NAMESPACE, a, close, parent);
    for (i = a + 1; i < brace; ++i) {
        if (!is_identifier(p, i)) {
            if (str_eq(pt(p, i), "[")) i = find_matching(p, i, brace);
            continue;
        }
        node_set_name(p->ir, n, pt(p, i));
        node_set_qualified_scope(p, n, pt(p, i));
        scope_push(p, pt(p, i));
        pushed++;
    }
    if (close > brace + 1) parse_items(p, brace + 1, close - 1, n, NULL);
    while (pushed--) scope_pop(p);
    return close;
}

/* using, typedef, concept: declarations that end with a `;`. */
static size_t parse_named_statement(Parser *p, NodeKind kind, size_t a, size_t b, int64_t parent) {
    size_t e = find_stmt_end(p, a, b + 1);
    int64_t n = add_range_node(p, kind, a, e, parent);
    if (kind == N_TYPEDEF) infer_decl_name_type(p, a, e, n);
    else if (is_identifier(p, a + 1)) node_set_name(p->ir, n, pt(p, a + 1));
    if (kind == N_USING_DECL && str_eq(pt(p, a + 2), "=") && a + 3 <= e)
        node_set_type_range(p, n, a + 3, str_eq(pt(p, e), ";") ? e - 1 : e);
    parser_apply_pending(p, n);
    return e;
}

/* A macro invocation used as a declaration: NAME(...) without `;`. */
static size_t macro_invocation_end(Parser *p, size_t a, size_t b) {
    size_t close;
    if (!is_identifier(p, a) || !str_eq(pt(p, a + 1), "(")) return TOK_NONE;
    close = find_matching(p, a + 1, b + 1);
    if (close >= b || str_eq(pt(p, close + 1), ";")) return TOK_NONE;
    return p->ir->tokens.v[close + 1].line > p->ir->tokens.v[close].line ? close : TOK_NONE;
}

/* A macro alone on its line in front of a declaration: BEGIN_NAMESPACE */
static int is_standalone_macro(Parser *p, size_t i, size_t b) {
    static const char *const starts[] = { "namespace", "template", "class", "struct", "union", "enum", "using", "typedef", "extern", "static",
        "inline", "constexpr", "virtual", "explicit", "friend", "public", "private", "protected", "@", NULL };
    const TokenVec *tv = &p->ir->tokens;
    return is_identifier(p, i) && i < b && tv->v[i + 1].line > tv->v[i].line && (tok_is_any(tv, i + 1, starts) || pk(p, i + 1) == TK_PP);
}

/* Parses the declaration at i and returns its last token (always >= i). */
static size_t parse_item(Parser *p, size_t i, size_t b, int64_t parent, ClassScope *cls) {
    const char *t = pt(p, i);
    size_t e;

    if (pk(p, i) == TK_PP) { parse_preprocessor(p, i, parent); return i; }
    if (str_eq(t, ";") || is_standalone_macro(p, i, b)) return i;

    if (cls && (str_eq(t, "public") || str_eq(t, "protected") || str_eq(t, "private"))) {
        cls->access = str_eq(t, "public") ? NF_ACCESS_PUBLIC : str_eq(t, "protected") ? NF_ACCESS_PROTECTED : NF_ACCESS_PRIVATE;
        while (i < b && !str_eq(pt(p, i), ":")) i++;
        return i;
    }
    if (str_eq(t, "[") && str_eq(pt(p, i + 1), "[")) {
        e = find_matching(p, i, b + 1);
        parse_attributes(p, i, e, parent);
        return e;
    }
    if (str_eq(t, "template") && str_eq(pt(p, i + 1), "<")) {
        e = parse_template(p, i, b, parent, cls);
        if (e != TOK_NONE) return e;
    }
    if (!cls && (str_eq(t, "namespace") || (str_eq(t, "inline") && str_eq(pt(p, i + 1), "namespace"))))
        return parse_namespace(p, str_eq(t, "inline") ? i + 1 : i, b, parent);
    if (str_eq(t, "extern") && pk(p, i + 1) == TK_STRING && str_eq(pt(p, i + 2), "{")) {
        int64_t n;
        e = find_matching(p, i + 2, b + 1);
        n = ir_add_node(p->ir, N_LINKAGE_SPEC, i, e, parent);
        ir_add_child(p->ir, parent, n);
        if (e > i + 3) parse_items(p, i + 3, e - 1, n, NULL);
        return e;
    }
    if (str_eq(t, "export") && !str_eq(pt(p, i + 1), "{")) return i; /* prefix of the next item */
    if (str_eq(t, "using")) {
        NodeKind k = str_eq(pt(p, i + 1), "namespace") ? N_USING_DIRECTIVE : N_USING_DECL;
        return parse_named_statement(p, k, i, b, parent);
    }
    if (str_eq(t, "typedef") && (str_eq(pt(p, i + 1), "struct") || str_eq(pt(p, i + 1), "class") || str_eq(pt(p, i + 1), "union")) &&
        (e = parse_class(p, i + 1, b, parent, cls)) != TOK_NONE) return e;
    if (str_eq(t, "typedef")) return parse_named_statement(p, N_TYPEDEF, i, b, parent);
    if (str_eq(t, "concept")) return parse_named_statement(p, N_CONCEPT, i, b, parent);
    if (str_eq(t, "friend")) {
        int64_t n = ir_add_node(p->ir, N_FRIEND, i, i, parent);
        ir_add_child(p->ir, parent, n);
        e = parse_function(p, i + 1, b, n, NULL);
        if (e == TOK_NONE) e = find_stmt_end(p, i, b + 1);
        p->ir->nodes[n].last_tok = e;
        return e;
    }
    if (cls && str_eq(t, "property") && (e = parse_property(p, i, b, cls)) != TOK_NONE) return e;
    if ((str_eq(t, "class") || str_eq(t, "struct") || str_eq(t, "union")) &&
        (e = parse_class(p, i, b, parent, cls)) != TOK_NONE) return e;
    if (str_eq(t, "enum") && (e = parse_enum(p, i, b, parent, cls)) != TOK_NONE) return e;

    if ((e = parse_custom_decorator_decl(p, i, b, parent)) != TOK_NONE) return e;
    if ((e = parse_function(p, i, b, parent, cls)) != TOK_NONE) return e;
    if ((e = macro_invocation_end(p, i, b)) != TOK_NONE) return e;

    e = find_stmt_end(p, i, b + 1);
    if (str_eq(t, "static_assert") || str_eq(t, "@")) {
        int64_t n = add_range_node(p, N_EXPR, i, e, parent);
        add_expr_nodes(p, n, i, e);
    } else parse_variable(p, i, e, parent, cls);
    return e < i ? i : e;
}

/* Declarations of a..b. When p->i == a on entry (template header), only the
   first declaration is parsed and p->i receives its last token. */
void parse_items(Parser *p, size_t a, size_t b, int64_t parent, ClassScope *cls) {
    size_t i = a;
    int64_t safe = -1;
    int single = p->i == a;
    p->i = TOK_NONE;
    while (i <= b) {
        size_t e, pending = p->pending_decorator_n;
        int prefix = pk(p, i) == TK_PP || str_eq(pt(p, i), "[") || str_eq(pt(p, i), "export");
        if (str_eq(pt(p, i), "@")) { parse_decorator_sequence(p, &i, b); continue; }
        if (safe < 0 && (safe = parse_safe_declaration(p, i, b, parent, cls)) >= 0) { i++; continue; }
        e = parse_item(p, i, b, parent, cls);
        if (safe >= 0 && !prefix) { p->ir->nodes[safe].tok_b = e; safe = -1; }
        if (single && !prefix) { p->i = e; return; }
        /* A decorator only applies to the declaration right after it. */
        if (pending && p->pending_decorator_n && !prefix && !str_eq(pt(p, i), ";") &&
            !(cls && str_eq(pt(p, e), ":")))
            ir_die_at(p->ir, p->ir->nodes[p->pending_decorators[0]].first_tok, "decorator '%s' cannot be applied to this declaration",
                      p->ir->nodes[p->pending_decorators[0]].name);
        i = e + 1;
    }
    if (single) p->i = b;
}

void parse_source(IR *ir) {
    Parser p;
    take_own_words(ir);
    memset(&p, 0, sizeof(p));
    p.ir = ir;
    p.end = ir->tokens.n ? ir->tokens.n - 1 : 0;
    p.i = TOK_NONE;
    /* The driver may pre-seed the tree with declarations imported from
       headers under an existing root; parse into it. */
    if (ir->node_count && ir->nodes[0].kind == N_TRANSLATION_UNIT) p.root = 0;
    else p.root = ir_add_node(ir, N_TRANSLATION_UNIT, 0, p.end, -1);
    if (p.end) parse_items(&p, 0, p.end - 1, p.root, NULL);
    while (p.scope_n) scope_pop(&p);
    free(p.pending_decorators);
    free(p.scope);
}
