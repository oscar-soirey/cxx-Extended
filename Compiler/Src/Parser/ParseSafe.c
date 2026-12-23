/*
 * Parser/ParseSafe.c
 *
 * The words `safe` and `unsafe`, in front of a block, a function, a class or
 * a namespace:
 *
 *   safe { ... }     safe int f() { ... }     safe class A { ... };
 *
 * They stay ordinary names everywhere else: in `safe f();`, safe is a type.
 */

#include "Core/Common.h"
#include "Parser/ParserInternal.h"
#include "Core/Memory.h"
#include "Ir/Ir.h"
#include "Lexer/TokenNav.h"

static int is_safe_word(const TokenVec *tv, size_t i) { return tok_is(tv, i, "safe") || tok_is(tv, i, "unsafe"); }

/* Does the file define this name as a macro? It then keeps the meaning of
   the macro. */
int is_macro_name(const TokenVec *tv, const char *name) {
    size_t i;
    for (i = 0; i < tv->n; ++i) {
        const char *t = tv->v[i].text;
        if (tv->v[i].kind != TK_PP) continue;
        for (++t; isspace((unsigned char)*t); ++t) {}
        if (strncmp(t, "define", 6)) continue;
        for (t += 6; isspace((unsigned char)*t); ++t) {}
        if (!strncmp(t, name, strlen(name)) && !isalnum((unsigned char)t[strlen(name)]) && t[strlen(name)] != '_') return 1;
    }
    return 0;
}

/* The node covers the word only: the code after it is parsed as usual.
   tok_a..tok_b tells what it applies to. */
static int64_t add_safe_node(Parser *p, size_t i, int64_t parent) {
    int64_t n = ir_add_node(p->ir, N_SAFE, i, i, parent);
    p->ir->nodes[n].aux = tok_is(&p->ir->tokens, i, "safe");
    p->ir->nodes[n].tok_a = i + 1;
    p->ir->nodes[n].tok_b = i;
    ir_add_child(p->ir, parent, n);
    return n;
}

/* After `safe name`: is `safe` the type of a declaration, as in `safe x;`? */
static int is_declarator(const TokenVec *tv, size_t i, size_t b, const ClassScope *cls) {
    static const char *const ends[] = { ";", "=", ",", "{", "[", ")", ":", NULL };
    const char *previous = cls ? cls->name : "";
    for (;; i += 2) {
        size_t next = i + 1;
        if (tok_is(tv, next, "<")) {
            size_t m = tok_template_close(tv, next, b);
            if (m == TOK_NONE) return 1;
            next = m + 1;
        }
        if (tok_is(tv, next, "(")) return strcmp(previous, tok_text(tv, i)) != 0; /* a constructor has no type */
        if (!tok_is(tv, next, "::")) return tok_is_any(tv, next, ends);
        if (!tok_is_ident(tv, next + 1)) return !tok_is(tv, next + 1, "~");
        previous = tok_text(tv, i);
        i = next - 1;
    }
}

int64_t parse_safe_declaration(Parser *p, size_t i, size_t b, int64_t parent, const ClassScope *cls) {
    static const char *const qualifiers[] = { "const", "volatile", NULL };
    const TokenVec *tv = &p->ir->tokens;
    size_t next = i + 1;
    if (!is_safe_word(tv, i) || next > b) return -1;
    while (tok_is_any(tv, next, qualifiers)) next++;
    if (tok_is_ident(tv, next)) { if (is_declarator(tv, next, b, cls)) return -1; }
    else if (!tok_is(tv, next, "~") && !tok_is(tv, next, "@") && (!tok_is_word(tv, next) || tok_is(tv, next, "operator"))) return -1;
    if (is_macro_name(tv, tok_text(tv, i))) return -1;
    return add_safe_node(p, i, parent);
}

/* safe { ... } in a function. `safe{1, 2};` creates an object of type safe. */
int parse_safe_block(Parser *p, int64_t parent, size_t i, size_t b) {
    const TokenVec *tv = &p->ir->tokens;
    size_t close, j;
    int64_t n;
    if (!is_safe_word(tv, i) || !tok_is(tv, i + 1, "{")) return 0;
    close = tok_match(tv, i + 1);
    if (close == TOK_NONE || close > b) return 0;
    for (j = i + 2; j < close && !tok_is(tv, j, ";"); ++j) {}
    if (j == close && close > i + 2 && !tok_is(tv, close - 1, "}")) return 0;
    if (is_macro_name(tv, tok_text(tv, i))) return 0;
    n = add_safe_node(p, i, parent);
    p->ir->nodes[n].tok_b = close;
    return 1;
}
