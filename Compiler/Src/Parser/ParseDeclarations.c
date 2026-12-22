/*
 * Parser/ParseDeclarations.c
 *
 * Functions, parameters, variables and attributes.
 */

#include "Core/Common.h"
#include "Parser/ParserInternal.h"
#include "Core/Memory.h"
#include "Ir/Ir.h"
#include "Lexer/Token.h"

/* ------------------------------------------------------------------------- */
/* Declarators                                                                */
/* ------------------------------------------------------------------------- */

static int is_cv_or_elaborated(Parser *p, size_t i) {
    static const char *const words[] = { "const", "volatile", "typename", "struct", "class", "union", "enum",
        "register", "constexpr", "mutable", "static", "inline", "extern", "this", NULL };
    return tok_is_any(&p->ir->tokens, i, words);
}

/* Token holding the declared name in the declarator a..b (no initialiser),
   or TOK_NONE for an abstract one (`int`, `const std::string&`). */
static size_t declarator_name(Parser *p, size_t a, size_t b) {
    const TokenVec *tv = &p->ir->tokens;
    size_t i = b, k;
    int typed = 0;
    /* pointer/reference to function or array: T (*name)(...) */
    for (k = a; k + 1 <= b; ++k) {
        size_t j = k + 1;
        if (!tok_is(tv, k, "(")) continue;
        while (j <= b && (tok_is(tv, j, "*") || tok_is(tv, j, "&") || tok_is(tv, j, "&&") || tok_is(tv, j, "const") || tok_is(tv, j, "::") ||
                          (tok_is_ident(tv, j) && tok_is(tv, j + 1, "::")))) j++;
        if (j > k + 1 && tok_is_ident(tv, j) && !tok_is(tv, j - 1, "::")) return j;
        break;
    }
    while (i > a && tok_is(tv, i, "]")) { /* array bounds */
        size_t m = tok_match(tv, i);
        if (m == TOK_NONE || m <= a) return TOK_NONE;
        i = m - 1;
    }
    if (i == a || !tok_is_ident(tv, i) || tok_is(tv, i - 1, "::")) return TOK_NONE;
    for (k = a; k < i; ++k) if (tok_is_word(tv, k) && !is_cv_or_elaborated(p, k)) { typed = 1; break; }
    return typed ? i : TOK_NONE;
}

/* Sets name, type and value of a variable, field or parameter declared by
   a..b. The value is the initialiser after `=` when there is one, otherwise
   the whole declaration text. */
void infer_decl_name_type(Parser *p, size_t a, size_t b, int64_t n) {
    const TokenVec *tv = &p->ir->tokens;
    size_t i, end = b, eq = TOK_NONE, name;
    if (str_eq(pt(p, b), ";") && b > a) end = b - 1;
    for (i = a; i <= b; ++i) {
        const char *t = pt(p, i);
        if (str_eq(t, "(") || str_eq(t, "[")) { size_t m = find_matching(p, i, b + 1); i = m; continue; }
        if (str_eq(t, "<")) { size_t m = tok_template_close(tv, i, b); if (m != TOK_NONE) i = m; continue; }
        if (str_eq(t, "=") || str_eq(t, ":") || str_eq(t, "{")) {
            if (i > a) end = i - 1;
            if (str_eq(t, "=")) eq = i;
            else if (str_eq(t, ":")) { /* bit-field, possibly with an initialiser */
                for (; i <= b; ++i) if (str_eq(pt(p, i), "=")) { eq = i; break; }
            }
            break;
        }
        if (str_eq(t, ";")) break;
    }
    name = declarator_name(p, a, end);
    /* `T name(args);` */
    if (name == TOK_NONE && str_eq(pt(p, end), ")")) {
        size_t open = tok_match(tv, end);
        if (open != TOK_NONE && open > a + 1) name = declarator_name(p, a, open - 1);
    }
    if (name != TOK_NONE) {
        node_set_name(p->ir, n, pt(p, name));
        node_set_qualified_scope(p, n, pt(p, name));
        node_set_type_range(p, n, a, name - 1);
        if (str_eq(pt(p, name + 1), "[") && name < b) p->ir->nodes[n].flags |= NF_ARRAY;
    } else {
        node_set_type_range(p, n, a, end);
    }
    if (eq != TOK_NONE && eq < b) node_set_value_range(p, n, eq + 1, b);
    else node_set_value_range(p, n, a, b);
    if (eq != TOK_NONE) p->ir->nodes[n].flags |= NF_HAS_INITIALIZER;
}

/* One N_PARAM_DECL per parameter, with its name, type and default value. */
void parse_parameters(Parser *p, int64_t fn, size_t a, size_t b) {
    const TokenVec *tv = &p->ir->tokens;
    size_t next = a, s, e;
    if (a > b) return;
    while (tok_next_item(tv, &next, b, 0, &s, &e)) {
        int64_t pn;
        if (s == e && str_eq(pt(p, s), "void")) continue;
        pn = ir_add_node(p->ir, N_PARAM_DECL, s, e, fn);
        infer_decl_name_type(p, s, e, pn);
        if (p->ir->nodes[pn].flags & NF_HAS_INITIALIZER) p->ir->nodes[pn].flags |= NF_PARAM_HAS_DEFAULT;
        if (tv->v[s].own) p->ir->nodes[pn].flags |= NF_OWN;
        ir_add_child(p->ir, fn, pn);
    }
}

/* ------------------------------------------------------------------------- */
/* Functions                                                                  */
/* ------------------------------------------------------------------------- */

/* First `(` of the declaration that can open a parameter list. */
static size_t find_param_paren(Parser *p, size_t a, size_t b) {
    static const char *const attr_like[] = { "decltype", "alignas", "explicit", "__declspec", "__attribute__", "noexcept", "requires", "typeof", NULL };
    const TokenVec *tv = &p->ir->tokens;
    size_t i;
    for (i = a; i <= b; ++i) {
        const char *t = pt(p, i);
        if (!strcmp(t, "operator")) { /* operator(), operator<, operator bool... */
            i++;
            if (str_eq(pt(p, i), "(") && str_eq(pt(p, i + 1), ")")) i += 2;
            while (i <= b && !str_eq(pt(p, i), "(")) {
                if (str_eq(pt(p, i), ";") || str_eq(pt(p, i), "{")) return TOK_NONE;
                i++;
            }
            return i <= b ? i : TOK_NONE;
        }
        if (tok_is_any(tv, i, attr_like) && str_eq(pt(p, i + 1), "(")) { i = find_matching(p, i + 1, b + 1); continue; }
        if (!strcmp(t, "[")) { i = find_matching(p, i, b + 1); continue; }
        if (!strcmp(t, "<")) { size_t m = tok_template_close(tv, i, b); if (m == TOK_NONE) return TOK_NONE; i = m; continue; }
        if (!strcmp(t, "(")) return i;
        if (!strcmp(t, ";") || !strcmp(t, "{") || !strcmp(t, "}") || !strcmp(t, "=") || !strcmp(t, ",") || !strcmp(t, ".") ||
            !strcmp(t, "->") || !strcmp(t, "@") || !strcmp(t, "?") || !strcmp(t, "+") || !strcmp(t, "-") || !strcmp(t, "!") ||
            !strcmp(t, ":")) return TOK_NONE;
        if (pk(p, i) == TK_PP || pk(p, i) == TK_NUMBER) return TOK_NONE;
    }
    return TOK_NONE;
}

/* Reads what follows the parameters: const, noexcept, -> type, `: a(1)`, =
   default... Returns 0 when it cannot be a function. */
int function_shape(Parser *p, size_t close_paren, size_t b, FunctionShape *out) {
    static const char *const qualifiers[] = { "const", "volatile", "&", "&&", "override", "final", "mutable", "try", "constexpr", "consteval", "static", NULL };
    const TokenVec *tv = &p->ir->tokens;
    size_t j = close_paren + 1;
    out->init_colon = out->body_open = TOK_NONE;
    while (j <= b) {
        const char *t = pt(p, j);
        if (tok_is_any(tv, j, qualifiers)) { j++; continue; }
        if (!strcmp(t, "noexcept") || !strcmp(t, "throw") || !strcmp(t, "__attribute__")) {
            j++;
            if (str_eq(pt(p, j), "(")) j = find_matching(p, j, b + 1) + 1;
            continue;
        }
        if (!strcmp(t, "[") && str_eq(pt(p, j + 1), "[")) { j = find_matching(p, j, b + 1) + 1; continue; }
        if (tok_is_ident(tv, j)) { /* a macro: f() NOEXCEPT_IF(x) { */
            j++;
            if (str_eq(pt(p, j), "(")) j = find_matching(p, j, b + 1) + 1;
            continue;
        }
        if (!strcmp(t, "requires")) {
            j++;
            while (j <= b && !str_eq(pt(p, j), "{") && !str_eq(pt(p, j), ";")) {
                if (str_eq(pt(p, j), "requires")) { /* requires-expression: requires (T t) { ... } */
                    j++;
                    if (str_eq(pt(p, j), "(")) j = find_matching(p, j, b + 1) + 1;
                    if (str_eq(pt(p, j), "{")) j = find_matching(p, j, b + 1);
                } else if (str_eq(pt(p, j), "(")) j = find_matching(p, j, b + 1);
                j++;
            }
            continue;
        }
        if (!strcmp(t, "->")) { /* trailing return type */
            j++;
            while (j <= b && !str_eq(pt(p, j), "{") && !str_eq(pt(p, j), ";") && !str_eq(pt(p, j), "=") &&
                   !str_eq(pt(p, j), "requires") && !str_eq(pt(p, j), "override") && !str_eq(pt(p, j), "final")) {
                if (str_eq(pt(p, j), "(") || str_eq(pt(p, j), "[")) j = find_matching(p, j, b + 1);
                j++;
            }
            continue;
        }
        if (!strcmp(t, ":")) { /* constructor initialisers: name(...) or name{...} */
            out->init_colon = j++;
            while (j <= b) {
                while (j <= b && !str_eq(pt(p, j), "(") && !str_eq(pt(p, j), "{")) {
                    size_t m = str_eq(pt(p, j), "<") ? tok_template_close(tv, j, b) : TOK_NONE;
                    if (str_eq(pt(p, j), ";")) return 0;
                    j = m != TOK_NONE ? m + 1 : j + 1;
                }
                if (j > b) return 0;
                j = find_matching(p, j, b + 1) + 1;
                if (str_eq(pt(p, j), "...")) j++;
                if (!str_eq(pt(p, j), ",")) break;
                j++;
            }
            continue;
        }
        if (!strcmp(t, "=")) { /* = 0, = default, = delete */
            if (!str_eq(pt(p, j + 1), "0") && !str_eq(pt(p, j + 1), "default") && !str_eq(pt(p, j + 1), "delete")) return 0;
            out->end = find_stmt_end(p, j, b + 1);
            return 1;
        }
        if (!strcmp(t, ";")) { out->end = j; return 1; }
        if (!strcmp(t, "{")) {
            size_t close = find_matching(p, j, b + 1);
            out->body_open = j;
            while (str_eq(pt(p, close + 1), "catch") && close + 2 <= b) { /* function-try-block */
                size_t c = find_matching(p, close + 2, b + 1);
                if (c + 1 > b || !str_eq(pt(p, c + 1), "{")) break;
                close = find_matching(p, c + 1, b + 1);
            }
            out->end = close;
            return 1;
        }
        return 0;
    }
    return 0;
}

/* `T name(4, "x")` is a variable, not a function: its "parameters" are
   values. */
static int params_are_arguments(Parser *p, size_t open, size_t close) {
    const TokenVec *tv = &p->ir->tokens;
    size_t next = open + 1, s, e;
    if (close <= open + 1) return 0;
    while (tok_next_item(tv, &next, close - 1, 1, &s, &e)) {
        uint32_t k = pk(p, s);
        if (k == TK_NUMBER || k == TK_STRING || k == TK_CHAR || k == TK_INTERP_BEGIN) return 1;
        if (tok_is(tv, s, "&") || tok_is(tv, s, "-") || tok_is(tv, s, "{") || tok_is(tv, s, "!") || tok_is(tv, s, "*") ||
            tok_is(tv, s, "true") || tok_is(tv, s, "false") || tok_is(tv, s, "nullptr") || tok_is(tv, s, "new") ||
            tok_is(tv, s, "[") || tok_is(tv, s, "(") || tok_is(tv, s, "this")) return 1;
        if (tok_is_ident(tv, s) && tok_is(tv, s + 1, "=")) return 1; /* name=value */
        if (tok_is(tv, e, ")") && tok_match(tv, e) == s + 1) return 1; /* f(x) */
    }
    return 0;
}

/* Tries to read a function at a. The name in front of the `(` tells a
   constructor, destructor, operator or method from a function. Returns its
   last token, or TOK_NONE. */
size_t parse_function(Parser *p, size_t a, size_t b, int64_t parent, const ClassScope *cls) {
    const TokenVec *tv = &p->ir->tokens;
    size_t open = find_param_paren(p, a, b), close, name_i, name_first;
    FunctionShape shape;
    NodeKind kind = N_FUNCTION;
    int64_t fn;
    if (open == TOK_NONE || open == a) return TOK_NONE;
    close = tok_match(tv, open);
    if (close == TOK_NONE || close > b || !function_shape(p, close, b, &shape)) return TOK_NONE;

    /* Name right before `(`: f, f<int>, operator+, ~T */
    name_i = open - 1;
    for (name_first = open; name_first-- > a;) if (str_eq(pt(p, name_first), "operator")) break;
    if (name_first >= a && name_first < open && str_eq(pt(p, name_first), "operator")) {
        name_i = name_first;
        kind = N_OPERATOR_FUNCTION;
    } else {
        if (str_eq(pt(p, name_i), ">") || str_eq(pt(p, name_i), ">>")) {
            size_t lt = tok_template_open(tv, name_i, a);
            if (lt == TOK_NONE || lt == a) return TOK_NONE;
            name_i = lt - 1;
        }
        if (!is_identifier(p, name_i)) return TOK_NONE;
    }
    {
        /* Out-of-line members: Type::name(...) */
        size_t q = name_i;
        const char *owner = NULL;
        int dtor = name_i > a && str_eq(pt(p, name_i - 1), "~");
        if (dtor) q--;
        if (q >= a + 2 && str_eq(pt(p, q - 1), "::")) {
            size_t o = q - 2;
            if (str_eq(pt(p, o), ">")) { size_t lt = tok_template_open(tv, o, a); o = lt != TOK_NONE && lt > a ? lt - 1 : o; }
            if (is_identifier(p, o)) owner = pt(p, o);
        }
        if (kind != N_OPERATOR_FUNCTION) {
            const char *class_name = cls ? cls->name : owner;
            if (dtor) kind = N_DESTRUCTOR;
            else if (class_name && *class_name && str_eq(pt(p, name_i), class_name)) kind = N_CONSTRUCTOR;
            else if (cls) kind = N_METHOD;
        }
        /* An ordinary call such as `add(x);` has nothing in front of its name. */
        if (kind == N_FUNCTION && name_i == a) {
            /* deduction guide: Name(params) -> Name<args>; */
            return str_eq(pt(p, close + 1), "->") && shape.body_open == TOK_NONE ? shape.end : TOK_NONE;
        }
        if (kind == N_METHOD && name_i == a) return TOK_NONE; /* a macro: Q_PROPERTY(...) */
        if (kind == N_FUNCTION && shape.body_open == TOK_NONE && params_are_arguments(p, open, close)) return TOK_NONE;
    }

    fn = ir_add_node(p->ir, kind, a, shape.end, parent);
    node_set_name(p->ir, fn, pt(p, name_i));
    {
        /* Qualify with the written scope: `Node::bump` in namespace Engine is
           Engine::Node::bump. */
        size_t q = name_i;
        char *joined, *qualified;
        if (kind != N_OPERATOR_FUNCTION && q > a && !str_eq(pt(p, q - 1), "~")) q = tok_postfix_start(tv, name_i, a);
        if (str_eq(pt(p, q), "::")) q++;
        joined = q < name_i ? join_qualified(p, q, name_i) : xstrdup0(pt(p, name_i));
        qualified = scope_qualified(p, joined);
        node_set_qualified(p->ir, fn, qualified);
        if (kind == N_OPERATOR_FUNCTION) node_set_resolved(p->ir, fn, qualified);
        if (q > a) node_set_return_range(p, fn, a, q - 1);
        free(joined);
        free(qualified);
    }
    p->ir->nodes[fn].tok_a = open;
    p->ir->nodes[fn].tok_b = shape.body_open == TOK_NONE ? UINT64_MAX : shape.body_open;
    if (cls) mark_access(p->ir, fn, cls->access);
    ir_add_child(p->ir, parent, fn);
    if (close > open + 1) {
        parse_parameters(p, fn, open + 1, close - 1);
        /* Default arguments are expressions too. */
        add_expr_nodes(p, fn, open + 1, close - 1);
    }
    parser_apply_pending(p, fn);
    if (shape.init_colon != TOK_NONE && shape.body_open != TOK_NONE) add_expr_nodes(p, fn, shape.init_colon + 1, shape.body_open - 1);
    if (shape.body_open != TOK_NONE && shape.end > shape.body_open + 1) add_expr_nodes(p, fn, shape.body_open + 1, shape.end - 1);
    return shape.end;
}

/* ------------------------------------------------------------------------- */
/* Variables and attributes                                                   */
/* ------------------------------------------------------------------------- */

/* T a = 1, *b, c[3]; gives one node per variable. */
void parse_variable(Parser *p, size_t a, size_t end, int64_t parent, const ClassScope *cls) {
    static const char *const prefixes[] = { "static", "inline", "extern", "thread_local", "mutable", "constexpr", "const", NULL };
    const TokenVec *tv = &p->ir->tokens;
    size_t last = str_eq(pt(p, end), ";") && end > a ? end - 1 : end, next = a, s, e;
    char *type = NULL;
    int first = 1, own = tv->v[a].own;
    for (s = a; !own && s < last && tok_is_any(tv, s, prefixes); ++s) own = tv->v[s + 1].own; /* static own T x; */
    while (tok_next_item(tv, &next, last, 0, &s, &e)) {
        int64_t n = ir_add_node(p->ir, cls ? N_FIELD_DECL : N_VAR_DECL, s, next > last ? end : e, parent);
        if (first) {
            infer_decl_name_type(p, s, next > last ? end : e, n);
            type = xstrdup0(p->ir->nodes[n].type);
        } else { /* `int x = 0, *y;`: later declarators share the first type */
            size_t name = s;
            while (name < e && !is_identifier(p, name)) name++;
            node_set_name(p->ir, n, pt(p, name));
            node_set_qualified_scope(p, n, pt(p, name));
            node_set_type(p->ir, n, type);
            if (str_eq(pt(p, name + 1), "=") && name + 2 <= e) {
                node_set_value_range(p, n, name + 2, e);
                p->ir->nodes[n].flags |= NF_HAS_INITIALIZER;
            } else node_set_value_range(p, n, s, e);
        }
        if (cls) mark_access(p->ir, n, cls->access);
        if (own) p->ir->nodes[n].flags |= NF_OWN;
        ir_add_child(p->ir, parent, n);
        if (first) parser_apply_pending(p, n);
        add_expr_nodes(p, n, s, e);
        first = 0;
    }
    free(type);
}

void parse_attributes(Parser *p, size_t a, size_t b, int64_t parent) {
    int64_t n = ir_add_node(p->ir, N_ATTRIBUTE, a, b, parent);
    node_set_value_range(p, n, a, b);
    ir_add_child(p->ir, parent, n);
}
