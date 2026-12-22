/*
 * Parser/ParserCore.c
 *
 * Token access, scope tracking and node attribute helpers.
 */

#include "Core/Common.h"
#include "Parser/ParserInternal.h"
#include "Core/Memory.h"
#include "Core/StrBuf.h"
#include "Ir/Ir.h"
#include "Lexer/Token.h"

const char *pt(Parser *p, size_t i) {
    if (i >= p->ir->tokens.n) return "";
    return p->ir->tokens.v[i].text;
}

uint32_t pk(Parser *p, size_t i) {
    if (i >= p->ir->tokens.n) return TK_EOF;
    return p->ir->tokens.v[i].kind;
}

int is_word_tok(Parser *p, size_t i) {
    uint32_t k = pk(p, i);
    return k == TK_IDENTIFIER || k == TK_NUMBER || k == TK_STRING || k == TK_CHAR;
}

/* `dynamic` is the only CXXE word reserved everywhere; `property`, `match`,
   `defer`... are recognised from their context and stay usable as names. */
int is_keyword(const char *s) {
    return is_cpp_keyword(s) || strcmp(s, "dynamic") == 0;
}

int is_identifier(Parser *p, size_t i) {
    return pk(p, i) == TK_IDENTIFIER && !is_keyword(pt(p, i));
}

/* Matching bracket of open_i, clamped to end - 1 when unbalanced. */
size_t find_matching(Parser *p, size_t open_i, size_t end) {
    size_t m = tok_match(&p->ir->tokens, open_i);
    if (m == TOK_NONE || m < open_i || m >= end) return end ? end - 1 : 0;
    return m;
}

/* The `;` or `}` that ends the statement, ignoring those inside brackets. */
size_t find_stmt_end(Parser *p, size_t i, size_t end) {
    for (; i < end; ++i) {
        const char *t = pt(p, i);
        if (!strcmp(t, "(") || !strcmp(t, "[") || !strcmp(t, "{")) {
            size_t m = tok_match(&p->ir->tokens, i);
            if (m == TOK_NONE || m >= end) break;
            i = m;
        } else if (!strcmp(t, ";") || !strcmp(t, "}")) return i;
    }
    return end ? end - 1 : 0;
}

/* Source text of a..b, comments included, except those in front of a. */
char *token_range_text(Parser *p, size_t a, size_t b) {
    Str s;
    size_t i;
    str_init(&s);
    if (b < a) return xstrdup0("");
    if (b >= p->ir->tokens.n) b = p->ir->tokens.n - 1;
    for (i = a; i <= b; ++i) {
        if (i > a) str_put(&s, p->ir->tokens.v[i].trivia); /* not the comment above a declaration */
        str_put(&s, p->ir->tokens.v[i].text);
    }
    return str_take(&s);
}

/* `a :: b<int>` -> "a::b" */
char *join_qualified(Parser *p, size_t a, size_t b) {
    Str s;
    size_t i;
    int need = 0;
    str_init(&s);
    for (i = a; i <= b && i < p->ir->tokens.n; ++i) {
        const char *t = pt(p, i);
        if (is_identifier(p, i)) {
            if (need) str_put(&s, "::");
            str_put(&s, t);
            need = 1;
        }
    }
    if (!s.len && a <= b) str_put(&s, pt(p, a));
    return str_take(&s);
}

/* Name with the namespaces and classes around the current position. */
char *scope_qualified(Parser *p, const char *name) {
    Str s;
    size_t i;
    str_init(&s);
    for (i = 0; i < p->scope_n; ++i) {
        if (s.len) str_put(&s, "::");
        str_put(&s, p->scope[i]);
    }
    if (name && *name) {
        if (s.len) str_put(&s, "::");
        str_put(&s, name);
    }
    return str_take(&s);
}

/* Enters a namespace or a class; scope_pop leaves it. */
void scope_push(Parser *p, const char *name) {
    if (!name || !*name) return;
    if (p->scope_n == p->scope_cap) {
        p->scope_cap = p->scope_cap ? p->scope_cap * 2 : 16;
        p->scope = (char **)xrealloc(p->scope, p->scope_cap * sizeof(*p->scope));
    }
    p->scope[p->scope_n++] = xstrdup0(name);
}

void scope_pop(Parser *p) {
    if (p->scope_n) free(p->scope[--p->scope_n]);
}

void node_set_name(IR *ir, int64_t id, const char *s) {
    free(ir->nodes[id].name);
    ir->nodes[id].name = xstrdup0(s ? s : "");
}

void node_set_qualified(IR *ir, int64_t id, const char *s) {
    free(ir->nodes[id].qualified);
    ir->nodes[id].qualified = xstrdup0(s ? s : "");
}

void node_set_type(IR *ir, int64_t id, const char *s) {
    free(ir->nodes[id].type);
    ir->nodes[id].type = xstrdup0(s ? s : "");
}

void node_set_return(IR *ir, int64_t id, const char *s) {
    free(ir->nodes[id].return_type);
    ir->nodes[id].return_type = xstrdup0(s ? s : "");
}

void node_set_value(IR *ir, int64_t id, const char *s) {
    free(ir->nodes[id].value);
    ir->nodes[id].value = xstrdup0(s ? s : "");
}

void node_set_resolved(IR *ir, int64_t id, const char *s) {
    free(ir->nodes[id].resolved_name);
    ir->nodes[id].resolved_name = xstrdup0(s ? s : "");
}

void node_set_value_range(Parser *p, int64_t id, size_t a, size_t b) {
    char *s = token_range_text(p, a, b);
    node_set_value(p->ir, id, s);
    free(s);
}

void node_set_type_range(Parser *p, int64_t id, size_t a, size_t b) {
    char *s = token_range_text(p, a, b);
    node_set_type(p->ir, id, s);
    free(s);
}

void node_set_return_range(Parser *p, int64_t id, size_t a, size_t b) {
    char *s = token_range_text(p, a, b);
    node_set_return(p->ir, id, s);
    free(s);
}

void node_set_qualified_scope(Parser *p, int64_t id, const char *name) {
    char *s = scope_qualified(p, name);
    node_set_qualified(p->ir, id, s);
    free(s);
}

void node_set_name_range_owned(IR *ir, int64_t id, char *s) {
    node_set_name(ir, id, s);
    free(s);
}

void node_set_resolved_owned_scope(Parser *p, int64_t id, const char *name) {
    char *s = scope_qualified(p, name);
    node_set_resolved(p->ir, id, s);
    free(s);
}
