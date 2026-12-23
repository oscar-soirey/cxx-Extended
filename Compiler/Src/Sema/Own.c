/*
 * Sema/Own.c
 *
 * An `own` variable has one owner: it can be read, changed, moved and referred
 * to, but not copied.
 *
 * Every use of the variable is found by its name, then the tokens around it
 * tell what receives its value (check_use): a new variable, a parameter, a
 * return value... Most copies are refused here. When it depends on types that
 * cxxe does not know (`Text t = data;` copies if Text is the type of data), a
 * N_SAFE_CHECK node leaves the decision to the C++ compiler.
 *
 * Uses after a move are found by Sema/Borrow.c, which follows the `own`
 * variables even outside of safe code. A class with an `own` field cannot be
 * copied either: CodeGen/EmitOwn.c adds a member that prevents it.
 */

#include "Core/Common.h"
#include "Sema/Own.h"
#include "Core/Memory.h"
#include "Lexer/TokenNav.h"
#include "Sema/Resolve.h"
#include "Sema/Safety.h"
#include "Sema/TypeLookup.h"

typedef struct {
    size_t name;        /* token of the declaration */
    size_t from, to;    /* where it can be used */
    size_t type_a, type_b;
    int local;          /* destroyed at the end of the function: returning it moves it */
    int pointer;
    int number;         /* number or pointer: passing it is reading it */
} Owned;

typedef struct {
    IR *ir;
    const TokenVec *tv;
    Owned *vars;
    size_t n;
    uint8_t *names;     /* tokens that declare an own variable, for check_borrows */
} OwnCheck;

/* ------------------------------------------------------------------------- */
/* Syntax                                                                     */
/* ------------------------------------------------------------------------- */

/* Innermost bracket open at token i, or TOK_NONE at file level. */
static size_t enclosing_bracket(const TokenVec *tv, size_t i) {
    while (i-- > 0) {
        size_t m;
        if (tok_is(tv, i, "(") || tok_is(tv, i, "[") || tok_is(tv, i, "{")) return i;
        if (!tok_is(tv, i, ")") && !tok_is(tv, i, "]") && !tok_is(tv, i, "}")) continue;
        m = tok_match(tv, i);
        if (m != TOK_NONE && m < i) i = m;
    }
    return TOK_NONE;
}

/* Is the `{` at open a block of statements, not a list of values? */
static int is_block(const TokenVec *tv, size_t open) {
    static const char *const before[] = { ")", ";", "{", "}", "else", "do", "try", "const", "noexcept", "override", "final", "mutable",
        "defer", "safe", "unsafe", "spawn", "parallel", "get", "set", "]", NULL };
    return open == 0 || tok_is_any(tv, open - 1, before) || tv->v[open - 1].kind == TK_PP;
}

/* First token of the statement that contains i, whatever the brackets of its
   expressions. */
static size_t statement_start(const TokenVec *tv, size_t i) {
    static const char *const headers[] = { "for", "if", "while", "switch", "constexpr", "catch", NULL };
    size_t start = i;
    while (i-- > 0) {
        size_t m = tok_match(tv, i);
        if (tok_is(tv, i, ";") || tv->v[i].kind == TK_PP) break;
        if (tok_is(tv, i, "{") && is_block(tv, i)) break;
        if (tok_is(tv, i, "(") && i > 0 && tok_is_any(tv, i - 1, headers)) break;
        if (tok_is(tv, i, "}") && m != TOK_NONE && is_block(tv, m) && !tok_is(tv, i + 1, ")") && !tok_is(tv, i + 1, ",") && !tok_is(tv, i + 1, "(")) break;
        if (tok_is(tv, i, ":") && i > 0 && (tok_is(tv, i - 1, "public") || tok_is(tv, i - 1, "private") || tok_is(tv, i - 1, "protected") || tok_is(tv, i - 1, "default"))) break;
        if (tok_is(tv, i, "else") || tok_is(tv, i, "do")) break;
        if (tok_is(tv, i, ")") && m != TOK_NONE && m > 0 && tok_is_any(tv, m - 1, headers) && !tok_is(tv, m - 1, "catch")) break;
        if (m != TOK_NONE && m < i) i = m;
        start = i;
    }
    return start;
}

/* Last token of the statement at i, before its `;` or the closing bracket. */
static size_t statement_last(const TokenVec *tv, size_t i) {
    for (; i + 1 < tv->n; ++i) {
        size_t m = tok_match(tv, i);
        if (tok_is(tv, i, ";") || tok_is(tv, i, ")") || tok_is(tv, i, "]") || tok_is(tv, i, "}")) return i - 1;
        if (m != TOK_NONE && m > i) i = m;
    }
    return i;
}

/* Last token of the statement at i, block or else included. */
static size_t body_last(const TokenVec *tv, size_t i) {
    for (; i + 1 < tv->n; ++i) {
        size_t m = tok_match(tv, i);
        if (tok_is(tv, i, "}")) return i - 1;
        if (m != TOK_NONE && m > i) {
            int block = tok_is(tv, i, "{") && is_block(tv, i);
            i = m;
            if (!block) continue;
        } else if (!tok_is(tv, i, ";")) continue;
        if (!tok_is(tv, i + 1, "else")) return i;
    }
    return i;
}

/* Body of the function or lambda whose parameters are at open. */
static int parameters_scope(const IR *ir, size_t open, size_t *from, size_t *to) {
    const TokenVec *tv = &ir->tokens;
    size_t i, close = tok_match(tv, open);
    if (close == TOK_NONE) return 0;
    *from = close + 1;
    for (i = 0; i < ir_index(ir)->callable_n; ++i) {
        const IRNode *f = &ir->nodes[ir_index(ir)->callables[i]];
        if (f->tok_a != open || f->kind == N_LAMBDA || (f->flags & NF_EXTERNAL_DECL)) continue;
        *to = (size_t)f->last_tok;
        return f->tok_b != UINT64_MAX;
    }
    for (i = close + 1; i + 1 < tv->n; ++i) {
        if (tok_is(tv, i, "{")) { *to = tok_match(tv, i); return *to != TOK_NONE; }
        if (tok_is(tv, i, ";") || tok_is(tv, i, ")") || tok_is(tv, i, ",") || tok_is(tv, i, "}")) return 0;
        if (tok_is(tv, i, "(")) { i = tok_match(tv, i); if (i == TOK_NONE) return 0; }
    }
    return 0;
}

/* Tokens where the variable declared at `name` can be used. */
static int scope_of(const IR *ir, size_t name, size_t *from, size_t *to, int *parameter) {
    static const char *const headers[] = { "for", "if", "while", "switch", "constexpr", NULL };
    const TokenVec *tv = &ir->tokens;
    size_t open = enclosing_bracket(tv, name);
    *parameter = 0;
    *from = name + 1;
    if (open == TOK_NONE) { *to = tv->n - 2; return 1; }
    if (tok_is(tv, open, "[")) { /* structured binding or captures: see what is around */
        size_t close = tok_match(tv, open);
        if (is_lambda(tv, open)) {
            size_t body, end;
            lambda_parts(tv, open, tv->n - 1, &body, &end);
            if (body == TOK_NONE || end == TOK_NONE) return 0;
            *from = close + 1;
            *to = end;
            return 1;
        }
        *from = close + 1;
        open = enclosing_bracket(tv, open);
        if (open == TOK_NONE) { *to = tv->n - 2; return 1; }
    }
    if (tok_is(tv, open, "(")) {
        if (open > 0 && tok_is_any(tv, open - 1, headers)) { *to = body_last(tv, tok_match(tv, open) + 1); return 1; }
        *parameter = 1;
        return parameters_scope(ir, open, from, to);
    }
    *to = tok_match(tv, open);
    return *to != TOK_NONE;
}

/* Is the name at i the one of a declaration, which hides the others? */
static int declares_name(const TokenVec *tv, size_t i) {
    static const char *const after[] = { ";", "=", "(", "{", ",", ")", ":", "[", NULL };
    static const char *const not_types[] = { "return", "co_return", "co_yield", "co_await", "throw", "case", "goto", "new", "delete", "else", "and", "or", "not",
        "spawn", "defer", "match", "lock", NULL };
    size_t s = i, open = enclosing_bracket(tv, i);
    if (open != TOK_NONE && tok_is(tv, open, "[") && open > 0) {
        if (is_lambda(tv, open)) return tok_is(tv, i + 1, "=");
        return tok_is(tv, open - 1, "auto") || ((tok_is(tv, open - 1, "&") || tok_is(tv, open - 1, "&&")) && tok_is(tv, open - 2, "auto"));
    }
    if (i == 0 || !tok_is_any(tv, i + 1, after)) return 0;
    while (s > 0) {
        size_t p = s - 1;
        if (tok_is(tv, p, ">") || tok_is(tv, p, ">>")) { size_t lt = tok_template_open(tv, p, 0); if (lt == TOK_NONE) return 0; s = lt; continue; }
        if (tok_is_any(tv, p, not_types)) return 0;
        if (tok_is_word(tv, p) || tok_is(tv, p, "::") || tok_is(tv, p, "*") || tok_is(tv, p, "&") || tok_is(tv, p, "&&")) { s = p; continue; }
        break;
    }
    return s < i && type_end(tv, s, i) == i;
}

/* Does another declaration of the same name, after `from`, apply at token i? */
static int is_hidden(const IR *ir, const char *name, size_t from, size_t i) {
    size_t j, a, b;
    int parameter;
    for (j = from; j < i; ++j)
        if (tok_is(&ir->tokens, j, name) && declares_name(&ir->tokens, j) && scope_of(ir, j, &a, &b, &parameter) && a <= i && i <= b) return 1;
    return 0;
}

/* ------------------------------------------------------------------------- */
/* Copies                                                                     */
/* ------------------------------------------------------------------------- */

static void refuse(const OwnCheck *o, size_t use, const char *how) {
    const char *name = tok_text(o->tv, use);
    ir_die_at(o->ir, use, "'%s' is declared own and cannot be copied (%s): use std::move(%s) to give it away, or a reference", name, how, name);
}

/* Lets the C++ compiler refuse the value a..b if its type is the one told by
   type_a..type_b. */
static void add_type_check(OwnCheck *o, SafeCheck what, size_t a, size_t b, size_t type_a, size_t type_b) {
    IR *ir = o->ir;
    int64_t body = enclosing_body(ir, a), n = ir_add_node(ir, N_SAFE_CHECK, a, b, body >= 0 ? body : 0);
    ir->nodes[n].aux = what;
    ir->nodes[n].tok_a = type_a;
    ir->nodes[n].tok_b = type_b;
    ir_add_child(ir, body >= 0 ? body : 0, n);
}

/* std::vector v = data: a class template without its arguments. */
static int is_deduced_template(const TokenVec *tv, size_t a, size_t b) {
    static const char *const templates[] = { "vector", "optional", "pair", "tuple", "array", "deque", "list", "set", "map", "unordered_map", "unordered_set",
        "basic_string", "shared_ptr", "function", NULL };
    return b >= a + 2 && tok_is(tv, b - 1, "::") && tok_is(tv, b - 2, "std") && tok_is_any(tv, b, templates);
}

static int is_deduced_view(const TokenVec *tv, size_t a, size_t b) {
    static const char *const views[] = { "span", "reference_wrapper", "lock_guard", "unique_lock", "scoped_lock", "shared_lock", NULL };
    return b >= a && tok_is_any(tv, b, views);
}

/* Is type_a..type_b written like the type of the variable? */
static int same_type(const OwnCheck *o, const Owned *v, size_t a, size_t b, int pointer) {
    const TokenVec *tv = o->tv;
    size_t i = v->type_a, end = v->type_b;
    if (pointer != v->pointer) return 0;
    for (;; ++a, ++i) {
        while (a <= b && (tok_is(tv, a, "const") || tok_is(tv, a, "static"))) a++;
        while (i <= end && (tok_is(tv, i, "const") || tok_is(tv, i, "static"))) i++;
        if (a > b || i > end) return a > b && i > end;
        if (strcmp(tok_text(tv, a), tok_text(tv, i))) return 0;
    }
}

/* The value a..b initialises something of type type_a..type_b. */
static void check_type(OwnCheck *o, const Owned *v, size_t use, size_t a, size_t b, size_t type_a, size_t type_b, int pointer, const char *how) {
    const TokenVec *tv = o->tv;
    size_t i;
    while (type_a < type_b && (tok_is(tv, type_a, "static") || tok_is(tv, type_a, "inline") || tok_is(tv, type_a, "constexpr") || tok_is(tv, type_a, "thread_local") ||
                               tok_is(tv, type_a, "mutable") || tok_is(tv, type_a, "extern") || tok_is(tv, type_a, "virtual") || tok_is(tv, type_a, "explicit"))) type_a++;
    if (!pointer) for (i = type_a; i <= type_b; ++i) if (tok_is(tv, i, "auto")) refuse(o, use, how);
    if (pointer) for (i = type_a; i <= type_b; ++i) if (tok_is(tv, i, "auto")) return;
    if (is_deduced_template(tv, type_a, type_b) || same_type(o, v, type_a, type_b, pointer)) refuse(o, use, how);
    if (is_deduced_view(tv, type_a, type_b)) return;
    add_type_check(o, pointer ? SC_OWN_POINTER : SC_OWN_TYPE, a, b, type_a, type_b);
}

/* ------------------------------------------------------------------------- */
/* Arguments                                                                  */
/* ------------------------------------------------------------------------- */

/* Last word of a type outside of its template arguments, without the scope:
   "const std::vector<int>&" -> "vector". */
static void type_word(const char *type, char *out, size_t size) {
    int depth = 0;
    out[0] = 0;
    for (; *type; ++type) {
        size_t n = 0;
        if (*type == '<') depth++;
        else if (*type == '>') depth--;
        if (depth || !(isalpha((unsigned char)*type) || *type == '_')) continue;
        while (isalnum((unsigned char)type[n]) || type[n] == '_') n++;
        if (n < size && strncmp(type, "const", n) && strncmp(type, "volatile", n)) { memcpy(out, type, n); out[n] = 0; }
        type += n - 1;
    }
}

/* Does a parameter of this type take its own copy of the variable? */
static int takes_a_copy(const OwnCheck *o, const Owned *v, const IRNode *param) {
    static const char *const views[] = { "string_view", "span", "function", "reference_wrapper", "initializer_list", NULL };
    const char *type = param->type ? param->type : "";
    char word[128], own_word[128] = "";
    size_t i, depth = 0;
    const char *p;
    for (p = type; *p; ++p) {
        if (*p == '<') depth++;
        else if (*p == '>') depth--;
        else if (!depth && *p == '&') return 0;
        else if (!depth && *p == '*') return 0; /* v is passed with & or is a pointer */
    }
    if (v->number) return 0;
    type_word(type, word, sizeof(word));
    for (i = 0; views[i]; ++i) if (!strcmp(views[i], word)) return 0;
    if (v->type_a <= v->type_b && v->type_b < o->tv->n) {
        char *text = NULL;
        size_t from = (size_t)o->tv->v[v->type_a].byte_start, to = (size_t)o->tv->v[v->type_b].byte_end;
        text = xstrndup0((const char *)o->ir->source + from, to - from);
        type_word(text, own_word, sizeof(own_word));
        free(text);
    }
    if (!*own_word || !strcmp(own_word, "auto") || !strcmp(own_word, word) || !strcmp(word, "auto")) return 1;
    /* another name: the same type under an alias, or a conversion */
    for (i = 0; i < o->ir->node_count; ++i) {
        const IRNode *n = &o->ir->nodes[i];
        if ((n->kind == N_USING_DECL || n->kind == N_TYPEDEF || n->kind == N_TEMPLATE_TYPE_PARAM) && n->name && (!strcmp(n->name, word) || !strcmp(n->name, own_word))) return 1;
    }
    return 0;
}

/* Position of the argument at token a in the list that starts at open. */
static size_t argument_index(const TokenVec *tv, size_t open, size_t a) {
    size_t next = open + 1, close = tok_match(tv, open), s, e, index = 0;
    for (; close != TOK_NONE && tok_next_item(tv, &next, close - 1, 1, &s, &e); ++index) if (a >= s && a <= e) return index;
    return index;
}

/* What the functions visible under this name do with the argument: 1 a copy,
   0 no copy, -1 no such function. */
static int known_function_copies(const OwnCheck *o, const Owned *v, const char *callee, size_t index, const char *param_name) {
    const IRIndex *x = ir_index(o->ir);
    size_t k;
    int result = -1;
    for (k = 0; k < x->callable_n; ++k) {
        const IRNode *f = &o->ir->nodes[x->callables[k]];
        int64_t p;
        if (!f->name || strcmp(f->name, callee)) continue;
        p = param_name ? function_param_by_name(o->ir, f, param_name, NULL) : nth_child(o->ir, f, N_PARAM_DECL, index);
        if (p < 0) continue;
        if (!takes_a_copy(o, v, &o->ir->nodes[p])) return 0;
        result = 1;
    }
    return result;
}

/* Functions of the standard library that keep a copy of their argument. */
static int std_function_copies(const TokenVec *tv, size_t name, int member) {
    static const char *const methods[] = { "push_back", "push_front", "push", "insert", "insert_or_assign", "try_emplace", "emplace", "emplace_back", "emplace_front",
        "assign", "send", "set_value", "push_range", NULL };
    static const char *const functions[] = { "make_pair", "make_tuple", "make_optional", "make_any", "async", "bind", "exchange", NULL };
    return member ? tok_is_any(tv, name, methods) : name >= 2 && tok_is(tv, name - 1, "::") && tok_is(tv, name - 2, "std") && tok_is_any(tv, name, functions);
}

/* a..b is an argument of the call or initialiser opened at `open`. */
static void check_argument(OwnCheck *o, const Owned *v, size_t use, size_t a, size_t b, size_t open, const char *param_name) {
    static const char *const operators[] = { "if", "while", "for", "switch", "match", "sizeof", "decltype", "noexcept", "typeid", "alignof", "static_assert",
        "constexpr", "alignas", "lock", "assert", "requires", "catch", NULL };
    const TokenVec *tv = o->tv;
    size_t close = tok_match(tv, open), name = open - 1, start, n, k;
    int single = open + 1 == a && b + 1 == close, member;
    LocalVar *vars;
    if (open == 0 || close == TOK_NONE) return;
    if (tok_is(tv, open, "(") && tok_is_any(tv, open - 1, operators)) return;
    if (v->number && !std_function_copies(tv, name, tok_is(tv, name - 1, ".") || tok_is(tv, name - 1, "->"))) { /* reading it, unless a variable is made */
        start = statement_start(tv, open);
        for (n = local_variables(tv, start, statement_last(tv, start), &vars), k = 0; k < n; ++k)
            if (vars[k].name == name && single && !vars[k].reference) check_type(o, v, use, a, b, vars[k].type_a, vars[k].type_b, vars[k].pointer, "in a new variable");
        free(vars);
        return;
    }

    /* Type name(data), Type name{data} */
    start = statement_start(tv, open);
    n = local_variables(tv, start, statement_last(tv, start), &vars);
    for (k = 0; k < n; ++k) {
        LocalVar l = vars[k];
        if (l.name + 1 != open) continue;
        free(vars);
        if (l.reference) return;
        n = l.type_b;
        while (n > l.type_a && (tok_is(tv, n, ">") || tok_is(tv, n, ">>"))) n = tok_template_open(tv, n, l.type_a) - 1;
        if (known_function_copies(o, v, tok_text(tv, n), argument_index(tv, open, a), param_name) == 1) refuse(o, use, "by a constructor");
        if (single) { check_type(o, v, use, a, b, l.type_a, l.type_b, l.pointer, "in a new variable"); return; }
        if (tok_is(tv, open, "{") && known_function_copies(o, v, tok_text(tv, n), argument_index(tv, open, a), param_name) < 0) refuse(o, use, "in a list of values");
        return;
    }
    free(vars);
    if (tok_is(tv, name, ">") || tok_is(tv, name, ">>")) {
        size_t lt = tok_template_open(tv, name, 0);
        if (lt == TOK_NONE || lt == 0) return;
        if (tok_is(tv, lt - 1, "static_cast")) {
            if (!tok_is(tv, name - 1, "&") && !tok_is(tv, name - 1, "&&") && !tok_is(tv, name - 1, "void")) check_type(o, v, use, a, b, lt + 1, name - 1, 0, "by a static_cast");
            return;
        }
        name = lt - 1;
    }
    if (tok_is(tv, open, "{") && !tok_is_ident(tv, name)) refuse(o, use, "in a list of values");
    if (!tok_is_ident(tv, name)) return; /* f(x)(data): unknown */

    /* A::A(...) : member(data) */
    if (single && (tok_is(tv, name - 1, ":") || tok_is(tv, name - 1, ","))) {
        int64_t body = enclosing_body(o->ir, a), cls = body >= 0 ? owner_class(o->ir, body) : -1, c;
        if (body >= 0 && o->ir->nodes[body].kind == N_CONSTRUCTOR && open < o->ir->nodes[body].tok_b)
            for (c = cls >= 0 ? o->ir->nodes[cls].first_child : -1; c >= 0; c = o->ir->nodes[c].next_sibling)
                if (o->ir->nodes[c].kind == N_FIELD_DECL && str_eq(o->ir->nodes[c].name, tok_text(tv, name))) {
                    add_type_check(o, SC_OWN_MEMBER, a, b, name, name);
                    return;
                }
    }
    member = tok_is(tv, name - 1, ".") || tok_is(tv, name - 1, "->") || tok_is(tv, name - 1, "?->");
    start = tok_postfix_start(tv, name, 0);
    if (start > 0 && tok_is(tv, start - 1, "spawn")) refuse(o, use, "a task copies its arguments");
    switch (known_function_copies(o, v, tok_text(tv, name), argument_index(tv, open, a), param_name)) {
    case 1: refuse(o, use, "by a parameter passed by value"); break;
    case 0: return;
    default: break;
    }
    if ((tok_is(tv, name, "make_unique") || tok_is(tv, name, "make_shared")) && tok_is(tv, name + 1, "<")) { /* calls the constructor */
        size_t type = open - 1;
        const char *constructed;
        for (type--; tok_is(tv, type, ">"); type--) type = tok_template_open(tv, type, name);
        constructed = tok_text(tv, type);
        if (known_function_copies(o, v, constructed, argument_index(tv, open, a), param_name) == 1) refuse(o, use, "by a constructor");
        if (single && same_type(o, v, name + 2, open - 2, 0)) refuse(o, use, "in a new object");
        return;
    }
    if (std_function_copies(tv, name, member)) refuse(o, use, "this function keeps a copy");
    if (tok_is(tv, open, "{")) {
        if (single) check_type(o, v, use, a, b, start, open - 1, 0, "in a new object");
        else refuse(o, use, "in a list of values");
    }
}

/* ------------------------------------------------------------------------- */
/* Uses                                                                       */
/* ------------------------------------------------------------------------- */

/* A lambda [=] between the declaration and the use copies the variable. */
static void check_captures(const OwnCheck *o, size_t declared, size_t use) {
    const TokenVec *tv = o->tv;
    size_t open = use;
    while ((open = enclosing_bracket(tv, open)) != TOK_NONE && open > declared) {
        size_t i, body, end;
        if (!tok_is(tv, open, "{")) continue;
        for (i = open; i-- > declared;) {
            if (tok_is(tv, i, ";") || tok_is(tv, i, "{") || tok_is(tv, i, "}")) break;
            if (!is_lambda(tv, i)) continue;
            lambda_parts(tv, i, tv->n - 1, &body, &end);
            if (body != open) continue;
            if (tok_is(tv, i + 1, "=") && !tok_is(tv, tok_match(tv, i) - 1, tok_text(tv, use))) refuse(o, use, "captured by [=]");
            break;
        }
    }
}

/* Type returned by the function or lambda around i: 1 when found. */
static int enclosing_result(const OwnCheck *o, size_t i, size_t *type_a, size_t *type_b, int *getter) {
    const TokenVec *tv = o->tv;
    const IRNode *f;
    int64_t body;
    size_t open = i, k, name, close;
    *getter = 0;
    while ((open = enclosing_bracket(tv, open)) != TOK_NONE) { /* the innermost lambda */
        size_t brace, end;
        if (!tok_is(tv, open, "{")) continue;
        for (k = open; k-- > 0 && !tok_is(tv, k, ";") && !tok_is(tv, k, "{") && !tok_is(tv, k, "}");) {
            if (!is_lambda(tv, k)) continue;
            lambda_parts(tv, k, tv->n - 1, &brace, &end);
            if (brace != open) continue;
            for (; k < open; ++k) if (tok_is(tv, k, "->")) { *type_a = k + 1; *type_b = open - 1; return 1; }
            return 0;
        }
    }
    body = enclosing_body(o->ir, i);
    if (body < 0) return 0;
    f = &o->ir->nodes[body];
    if (f->kind == N_PROPERTY_GET) { *getter = 1; return 1; }
    if (f->tok_a == UINT64_MAX || f->tok_b == UINT64_MAX) return 0;
    close = tok_match(tv, (size_t)f->tok_a);
    for (k = close + 1; k < (size_t)f->tok_b; ++k) if (tok_is(tv, k, "->")) { *type_a = k + 1; *type_b = (size_t)f->tok_b - 1; return 1; }
    name = (size_t)f->tok_a - 1;
    if (f->kind == N_OPERATOR_FUNCTION) while (name > f->first_tok && !tok_is(tv, name, "operator")) name--;
    else name = tok_postfix_start(tv, name, (size_t)f->first_tok);
    if (name <= f->first_tok) return 0;
    *type_a = (size_t)f->first_tok;
    *type_b = name - 1;
    return 1;
}

static void check_return(OwnCheck *o, const Owned *v, size_t use, size_t a, size_t b, int whole) {
    size_t type_a = 1, type_b = 0, i;
    int getter = 0;
    if (v->number || (whole && v->local && v->from <= a)) return; /* read, or moved */
    if (!enclosing_result(o, use, &type_a, &type_b, &getter)) refuse(o, use, "by return");
    if (getter) return;
    for (i = type_a; i <= type_b; ++i) {
        size_t m = tok_is(o->tv, i, "<") ? tok_template_close(o->tv, i, type_b) : TOK_NONE;
        if (m != TOK_NONE) { i = m; continue; }
        if (tok_is(o->tv, i, "&") || tok_is(o->tv, i, "&&") || tok_is(o->tv, i, "decltype")) return;
        if (tok_is(o->tv, i, "*")) return;
    }
    check_type(o, v, use, a, b, type_a, type_b, 0, "by return");
}

/* `= data` */
static void check_assignment(OwnCheck *o, const Owned *v, size_t use, size_t a, size_t b) {
    const TokenVec *tv = o->tv;
    size_t open = enclosing_bracket(tv, a), start, k, n;
    LocalVar *vars;
    if (open != TOK_NONE && tok_is(tv, open, "[")) refuse(o, use, "captured by a lambda");
    start = statement_start(tv, a);
    n = local_variables(tv, start, statement_last(tv, start), &vars);
    for (k = 0; k < n; ++k) {
        LocalVar l = vars[k];
        if (l.init_a > a || b > l.init_b || l.init_a <= start || !tok_is(tv, l.init_a - 1, "=")) continue;
        free(vars);
        if (l.reference || l.binding) { if (l.reference) return; refuse(o, use, "in new variables"); }
        if (open != TOK_NONE && open > l.init_a) check_argument(o, v, use, a, b, open, tok_text(tv, a - 2));
        else check_type(o, v, use, a, b, l.type_a, l.type_b, l.pointer, "in a new variable");
        return;
    }
    free(vars);
    if (open != TOK_NONE && open >= start) { /* f(name=data), Style{name=data}, {.name = data} */
        check_argument(o, v, use, a, b, open, tok_text(tv, a - 2));
        return;
    }
    if (a >= start + 2) add_type_check(o, SC_OWN_ASSIGNED, a, b, start, a - 2);
}

/* Use a..b of the variable, `use` being its name: what receives its value? */
static void check_own_use(OwnCheck *o, const Owned *v, size_t use, size_t a, size_t b) {
    const TokenVec *tv = o->tv;
    size_t open;
    int whole = 1;
    for (;;) { /* (data), c ? data : other */
        if (tok_is(tv, a - 1, "(") && tok_is(tv, b + 1, ")") && !(a >= 2 && (is_operand_before(tv, a - 2) || tok_is(tv, a - 2, ">") || (tok_is_word(tv, a - 2) &&
            !tok_is(tv, a - 2, "return") && !tok_is(tv, a - 2, "throw"))))) { a--; b++; continue; }
        if (tok_is(tv, a - 1, "?") || (tok_is(tv, a - 1, ":") && !tok_is(tv, b + 1, "{"))) {
            size_t i = a - 1, limit = statement_start(tv, a), depth = 0;
            for (; i > limit; --i) {
                size_t m = tok_match(tv, i);
                if (m != TOK_NONE && m < i) i = m;
                else if (m != TOK_NONE) break;
                else if (tok_is(tv, i, ":")) depth++;
                else if (tok_is(tv, i, "?") && --depth + 1 <= 1) break;
            }
            if (!tok_is(tv, i, "?") || i <= limit) return; /* case x: range-for */
            while (i > limit && !tok_is(tv, i - 1, "=") && !tok_is(tv, i - 1, ",") && !tok_is(tv, i - 1, "return") && !tok_is(tv, i - 1, "=>") &&
                   !(tok_match(tv, i - 1) != TOK_NONE && tok_match(tv, i - 1) > i - 1)) { size_t m = tok_match(tv, i - 1); i = m != TOK_NONE ? m : i - 1; }
            a = i;
            b = tok_expr_end(tv, a, tv->n - 2);
            whole = 0;
            if (a <= limit) return;
            continue;
        }
        break;
    }
    if (tok_is(tv, a - 1, "return") || tok_is(tv, a - 1, "co_return")) { if (tok_is(tv, b + 1, ";")) check_return(o, v, use, a, b, whole); return; }
    if (tok_is(tv, a - 1, "=>")) refuse(o, use, "as the result of match");
    if (tok_is(tv, a - 1, "throw")) { if (!v->local) refuse(o, use, "by throw"); return; }
    if (tok_is(tv, a - 1, ")") && !tok_is(tv, b + 1, "{")) { /* (Type)data */
        size_t cast = tok_match(tv, a - 1);
        if (v->number) return;
        if (cast != TOK_NONE && cast + 2 <= a - 1 && !(cast > 0 && (is_operand_before(tv, cast - 1) || tok_is_word(tv, cast - 1))) && type_end(tv, cast + 1, a - 2) == a - 1 &&
            !tok_is(tv, a - 2, "&") && !tok_is(tv, a - 2, "*") && !tok_is(tv, a - 2, "void")) check_type(o, v, use, a, b, cast + 1, a - 2, 0, "by a cast");
        return;
    }
    if (!tok_is(tv, b + 1, ",") && !tok_is(tv, b + 1, ")") && !tok_is(tv, b + 1, "}") && !tok_is(tv, b + 1, ";") && !tok_is(tv, b + 1, "]")) return; /* operand */
    if (tok_is(tv, a - 1, "=")) { check_assignment(o, v, use, a, b); return; }
    open = enclosing_bracket(tv, a);
    if (open == TOK_NONE || !(tok_is(tv, a - 1, ",") || a - 1 == open)) return;
    if (tok_is(tv, open, "[")) { if (is_lambda(tv, open)) refuse(o, use, "captured by a lambda"); return; }
    if (tok_is(tv, open, "{") && tok_is(tv, b + 1, ";")) return; /* { data; } */
    check_argument(o, v, use, a, b, open, NULL);
}

/* Uses that never copy, whatever is around: x.y, x[i], x(), x = ..., &x */
static int is_harmless_use(const TokenVec *tv, size_t a, size_t b) {
    static const char *const after[] = { ".", "->", "?->", "[", "(", "++", "--", "...", "::", ".*", "->*", NULL };
    static const char *const before[] = { "&", "*", "!", "~", "++", "--", "-", "+", "sizeof", "defer", NULL };
    return tok_is_any(tv, b + 1, after) || tok_is_assign_op(tv, b + 1) || (a > 0 && tok_is_any(tv, a - 1, before)) ||
           (a > 0 && (tv->v[a - 1].kind == TK_INTERP_BEGIN || tv->v[a - 1].kind == TK_INTERP_MID));
}

/* auto& alias = data: the reference cannot be used to copy it either. */
static void follow_reference(OwnCheck *o, const Owned *v, size_t a, size_t b) {
    const TokenVec *tv = o->tv;
    size_t start = statement_start(tv, a), n, k;
    LocalVar *vars;
    n = local_variables(tv, start, statement_last(tv, start), &vars);
    for (k = 0; k < n; ++k) {
        Owned r = *v;
        int parameter;
        if (!vars[k].reference || vars[k].binding || vars[k].range_for || vars[k].init_a != a || vars[k].init_b != b) continue;
        r.name = vars[k].name;
        r.local = 0;
        if (!scope_of(o->ir, r.name, &r.from, &r.to, &parameter)) continue;
        o->vars = (Owned *)xrealloc(o->vars, (o->n + 1) * sizeof(*o->vars));
        o->vars[o->n++] = r;
    }
    free(vars);
}

/* ------------------------------------------------------------------------- */
/* Declarations                                                               */
/* ------------------------------------------------------------------------- */

static int is_number_type(const TokenVec *tv, size_t a, size_t b) {
    static const char *const words[] = { "const", "static", "constexpr", "int", "char", "bool", "float", "double", "long", "short", "unsigned", "signed", "size_t",
        "int8_t", "int16_t", "int32_t", "int64_t", "uint8_t", "uint16_t", "uint32_t", "uint64_t", "std", "::", "volatile", "thread_local", "inline", "extern", NULL };
    for (; a <= b; ++a) if (!tok_is_any(tv, a, words)) return 0;
    return 1;
}

/* Is there a function body around i? A macro may hide the function itself:
   TEST(a, b) { ... } */
static int is_in_function(const TokenVec *tv, size_t i) {
    static const char *const before[] = { ")", "const", "noexcept", "override", "final", "get", "set", NULL };
    while ((i = enclosing_bracket(tv, i)) != TOK_NONE) if (tok_is(tv, i, "{") && i > 0 && tok_is_any(tv, i - 1, before)) return 1;
    return 0;
}

static void add_owned(OwnCheck *o, const LocalVar *l) {
    const TokenVec *tv = o->tv;
    Owned v;
    int parameter = 0;
    size_t i;
    memset(&v, 0, sizeof(v));
    v.name = l->name;
    v.type_a = l->type_a;
    v.type_b = l->type_b;
    v.pointer = l->pointer;
    v.number = l->pointer || is_number_type(tv, l->type_a, l->type_b);
    if (!scope_of(o->ir, l->name, &v.from, &v.to, &parameter)) return; /* function without body */
    v.local = !l->reference && (parameter || is_in_function(tv, l->name));
    for (i = l->type_a; i <= l->type_b; ++i) if (tok_is(tv, i, "static") || tok_is(tv, i, "thread_local")) v.local = 0;
    o->names[l->name] = 1;
    o->vars = (Owned *)xrealloc(o->vars, (o->n + 1) * sizeof(*o->vars));
    o->vars[o->n++] = v;
}

/* The declaration whose first token was marked. */
static void add_declaration(OwnCheck *o, size_t a) {
    static const char *const headers[] = { "for", "if", "while", "switch", "constexpr", NULL };
    const TokenVec *tv = o->tv;
    size_t open = enclosing_bracket(tv, a), n, k, last;
    LocalVar *vars;
    if (open != TOK_NONE && tok_is(tv, open, "(") && !(open > 0 && tok_is_any(tv, open - 1, headers))) { /* parameter */
        size_t next = a, s, e;
        LocalVar l;
        if (!tok_next_item(tv, &next, tok_match(tv, open) - 1, 0, &s, &e)) return;
        o->names[a] = 1; /* Borrow.c knows a parameter by its first token */
        n = local_variables(tv, a, e, &vars);
        if (!n) return;
        l = vars[0];
        free(vars);
        add_owned(o, &l);
        return;
    }
    last = statement_last(tv, a);
    n = local_variables(tv, a, last, &vars);
    if (!n) ir_die_at(o->ir, a, "'own' applies to variables, fields and parameters");
    for (k = 0; k < n; ++k) add_owned(o, &vars[k]);
    free(vars);
}

/* ------------------------------------------------------------------------- */
/* Fields                                                                     */
/* ------------------------------------------------------------------------- */

static int is_base_of(const IR *ir, int64_t base, int64_t cls, int depth) {
    size_t next = 0;
    int64_t b;
    if (cls == base) return 1;
    if (cls < 0 || depth > 16) return 0;
    while (next_base_class(ir, cls, &next, &b)) if (b >= 0 && is_base_of(ir, base, b, depth + 1)) return 1;
    return 0;
}

/* Every use of an own field, in the methods of its class and through objects
   whose class is known. */
static void check_field_uses(OwnCheck *o, int64_t field) {
    IR *ir = o->ir;
    const TokenVec *tv = o->tv;
    const char *name = ir->nodes[field].name;
    int64_t cls = ir->nodes[field].parent;
    size_t i;
    Owned v;
    if (!name || !*name) return;
    memset(&v, 0, sizeof(v));
    v.type_a = 1;
    if (!(ir->nodes[field].flags & NF_EXTERNAL_DECL)) {
        LocalVar *vars;
        size_t a = (size_t)ir->nodes[field].first_tok, n = local_variables(tv, a, statement_last(tv, a), &vars);
        if (n) { v.type_a = vars[0].type_a; v.type_b = vars[0].type_b; v.pointer = vars[0].pointer; v.number = vars[0].pointer || is_number_type(tv, v.type_a, v.type_b); }
        free(vars);
    }
    for (i = 1; i + 1 < tv->n; ++i) {
        size_t a = i;
        int64_t body;
        if (!tok_is(tv, i, name) || !tok_is_ident(tv, i)) continue;
        body = enclosing_body(ir, i);
        if (tok_is(tv, i - 1, ".") || tok_is(tv, i - 1, "->")) {
            a = tok_postfix_start(tv, i, 0);
            if (tok_is(tv, i - 2, "this")) { if (body < 0 || !is_base_of(ir, cls, owner_class(ir, body), 0)) continue; }
            else if (!is_base_of(ir, cls, receiver_class_of(ir, a, i - 1), 0)) continue;
            else if (a > 0 && tok_is(tv, a - 1, "*")) continue;
        } else {
            size_t from;
            if (tok_is(tv, i - 1, "::") || tok_is(tv, i - 1, "?->") || body < 0 || !is_base_of(ir, cls, owner_class(ir, body), 0)) continue;
            from = (size_t)(ir->nodes[body].tok_a != UINT64_MAX ? ir->nodes[body].tok_a : ir->nodes[body].first_tok);
            if (declares_name(tv, i) || is_hidden(ir, name, from, i)) continue;
        }
        if (is_harmless_use(tv, a, i)) continue;
        check_own_use(o, &v, i, a, i);
    }
}

/* ------------------------------------------------------------------------- */
/* Whole file                                                                 */
/* ------------------------------------------------------------------------- */

static int uses_own(const IR *ir) {
    size_t i;
    if (ir->has_own) return 1;
    for (i = 0; i < ir->node_count; ++i) if (ir->nodes[i].flags & NF_OWN) return 1;
    return 0;
}

void resolve_own(IR *ir) {
    OwnCheck o;
    size_t i, k, nodes = ir->node_count;
    if (!uses_own(ir)) return;
    memset(&o, 0, sizeof(o));
    o.ir = ir;
    o.tv = &ir->tokens;
    o.names = (uint8_t *)xcalloc(ir->tokens.n + 1, 1);
    for (i = 0; i < ir->tokens.n; ++i) {
        int64_t field = -1;
        if (!ir->tokens.v[i].own) continue;
        for (k = 0; k < nodes && field < 0; ++k)
            if (ir->nodes[k].kind == N_FIELD_DECL && (ir->nodes[k].flags & NF_OWN) && ir->nodes[k].first_tok <= i && i <= ir->nodes[k].last_tok) field = (int64_t)k;
        if (field >= 0 && ir->nodes[field].parent >= 0 && ir->nodes[ir->nodes[field].parent].kind == N_UNION)
            ir_die_at(ir, i, "'own' cannot be used in a union");
        if (field < 0) add_declaration(&o, i);
    }
    for (k = 0; k < o.n; ++k) { /* grows with the references */
        Owned v = o.vars[k];
        const char *name = tok_text(o.tv, v.name);
        for (i = v.from; i <= v.to && i + 1 < o.tv->n; ++i) {
            if (!tok_is(o.tv, i, name) || !tok_is_ident(o.tv, i) || tok_is(o.tv, i - 1, ".") || tok_is(o.tv, i - 1, "->") || tok_is(o.tv, i - 1, "::") ||
                tok_is(o.tv, i - 1, "?->") || declares_name(o.tv, i) || is_hidden(ir, name, v.from, i)) continue;
            check_captures(&o, v.name, i);
            if (is_harmless_use(o.tv, i, i)) continue;
            check_own_use(&o, &v, i, i, i);
            follow_reference(&o, &v, i, i);
        }
    }
    for (k = 0; k < nodes; ++k) if (ir->nodes[k].kind == N_FIELD_DECL && (ir->nodes[k].flags & NF_OWN)) check_field_uses(&o, (int64_t)k);
    check_own_moves(ir, o.names);
    free(o.names);
    free(o.vars);
}
