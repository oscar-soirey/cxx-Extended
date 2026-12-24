/*
 * Sema/Safety.c
 *
 * Forbidden constructs of safe code, and its checks (see Safety.h).
 *
 * cxxe does not know every type. What depends on them is left to helpers of
 * the runtime (stde::detail::at, not_null...): a N_SAFE_CHECK node wraps the
 * expression, and the C++ compiler picks the check or reports the error.
 */

#include "Core/Common.h"
#include "Sema/Safety.h"
#include "Core/Memory.h"
#include "Core/StrBuf.h"
#include "Lexer/TokenNav.h"
#include "Sema/TypeLookup.h"

/* ------------------------------------------------------------------------- */
/* Syntax                                                                     */
/* ------------------------------------------------------------------------- */

int is_operand_before(const TokenVec *tv, size_t i) {
    static const char *const values[] = { ")", "]", "this", "true", "false", "nullptr", NULL };
    static const char *const headers[] = { "if", "while", "for", "switch", "constexpr", NULL };
    uint32_t k = tv->v[i].kind;
    if (tok_is(tv, i, ")")) {
        size_t open = tok_match(tv, i);
        return !(open != TOK_NONE && open > 0 && tok_is_any(tv, open - 1, headers));
    }
    return tok_is_ident(tv, i) || k == TK_NUMBER || k == TK_STRING || k == TK_CHAR || k == TK_INTERP_END || tok_is_any(tv, i, values);
}

/* A word after which an expression starts: `return a[i]`, not `int a[3]`. */
static int starts_expression(const TokenVec *tv, size_t i) {
    static const char *const words[] = { "return", "else", "do", "case", "throw", "co_return", "co_yield", "co_await", "and", "or", "not", "in",
        "defer", "match", "delete", NULL };
    return tok_is_any(tv, i, words);
}

/* auto& [a, b] = value: each name is a variable made from the same value. */
static size_t local_bindings(const TokenVec *tv, const LocalVar *base, size_t open, size_t b, LocalVar **out) {
    size_t close = tok_match(tv, open), i, n = 0;
    if (close == TOK_NONE || close >= b) return 0;
    *out = (LocalVar *)xcalloc(close - open, sizeof(**out));
    for (i = open + 1; i < close; ++i) {
        LocalVar *v = &(*out)[n];
        if (!tok_is_ident(tv, i)) continue;
        *v = *base;
        v->name = v->last = i;
        v->binding = 1;
        v->range_for = tok_is(tv, close + 1, ":");
        v->init_a = close + 2;
        v->init_b = b;
        n++;
    }
    return n;
}

size_t local_variables(const TokenVec *tv, size_t a, size_t b, LocalVar **out) {
    static const char *const after_name[] = { "=", "(", "{", "[", ",", ":", NULL };
    LocalVar base;
    size_t i, n = 0;
    *out = NULL;
    memset(&base, 0, sizeof(base));
    if (a > b || starts_expression(tv, a)) return 0;
    i = type_end(tv, a, b);
    if (i == TOK_NONE || i > b) return 0;
    base.type_a = a;
    for (; i > a + 1 && (tok_is(tv, i - 1, "*") || tok_is(tv, i - 1, "&") || tok_is(tv, i - 1, "&&") || tok_is(tv, i - 1, "const")); --i) {
        if (tok_is(tv, i - 1, "*")) base.pointer = 1;
        else if (!tok_is(tv, i - 1, "const") && !base.pointer) base.reference = 1;
    }
    base.type_b = i - 1;
    while (tok_is(tv, i, "*") || tok_is(tv, i, "&") || tok_is(tv, i, "&&") || tok_is(tv, i, "const")) i++;
    if (tok_is(tv, i, "[") && tok_is(tv, base.type_b, "auto")) return local_bindings(tv, &base, i, b, out);
    for (;;) {
        LocalVar v = base;
        if (!tok_is_ident(tv, i) || (i < b && !tok_is_any(tv, i + 1, after_name))) { free(*out); *out = NULL; return 0; }
        v.name = i;
        v.init_a = 1;
        v.init_b = 0;
        while (i < b && tok_is(tv, i + 1, "[")) { i = tok_match(tv, i + 1); if (i == TOK_NONE || i > b) { free(*out); *out = NULL; return 0; } }
        if (i < b && (tok_is(tv, i + 1, "=") || tok_is(tv, i + 1, ":"))) {
            v.range_for = tok_is(tv, i + 1, ":");
            v.init_a = i + 2;
            v.init_b = i = v.range_for ? b : tok_expr_end(tv, i + 2, b);
        } else if (i < b && (tok_is(tv, i + 1, "(") || tok_is(tv, i + 1, "{"))) {
            size_t close = tok_match(tv, i + 1);
            if (close == TOK_NONE || close > b) { free(*out); *out = NULL; return 0; }
            v.init_a = i + 2;
            v.init_b = close - 1;
            i = close;
        }
        v.last = i;
        *out = (LocalVar *)xrealloc(*out, (n + 1) * sizeof(**out));
        (*out)[n++] = v;
        if (i >= b) return n;
        if (!tok_is(tv, i + 1, ",")) { free(*out); *out = NULL; return 0; }
        for (i += 2, base.pointer = base.reference = 0; tok_is(tv, i, "*") || tok_is(tv, i, "&"); ++i) {
            if (tok_is(tv, i, "*")) base.pointer = 1; else base.reference = 1;
        }
    }
}

/* ------------------------------------------------------------------------- */
/* Forbidden constructs                                                       */
/* ------------------------------------------------------------------------- */

typedef struct { const char *name, *advice; } Forbidden;

static const Forbidden forbidden_words[] = {
    { "new", "use std::make_unique or a container" },
    { "delete", "let std::unique_ptr or a container free the memory" },
    { "reinterpret_cast", "it can give any type to any memory" },
    { "const_cast", "it allows writing to constant objects" },
    { "goto", "use a loop or a function" },
    { "asm", "its effects cannot be checked" },
    { "union", "use std::variant" },
    { NULL, NULL }
};

static const Forbidden forbidden_functions[] = {
    { "malloc", "use a container or std::make_unique" }, { "calloc", "use a container or std::make_unique" },
    { "realloc", "use std::vector" }, { "free", "let the owner of the memory free it" }, { "alloca", "use std::array or std::vector" },
    { "memcpy", "use std::copy or an assignment" }, { "memmove", "use std::copy" }, { "memset", "use std::fill or an initialiser" },
    { "strcpy", "use std::string" }, { "strncpy", "use std::string" }, { "strcat", "use std::string" }, { "strncat", "use std::string" },
    { "sprintf", "use $\"...\" or std::snprintf" }, { "vsprintf", "use std::vsnprintf" }, { "gets", "use std::getline" },
    { "va_arg", "use a variadic template" }, { "setjmp", "use an exception" }, { "longjmp", "use an exception" },
    { NULL, NULL }
};

static const Forbidden *find_forbidden(const Forbidden *set, const char *name) {
    for (; set->name; ++set) if (!strcmp(set->name, name)) return set;
    return NULL;
}

/* (T*)value */
static int is_pointer_cast(const TokenVec *tv, size_t i) {
    size_t close = tok_match(tv, i), after;
    if (close == TOK_NONE || close < i + 3 || !tok_is(tv, close - 1, "*") || (i > 0 && (is_operand_before(tv, i - 1) || tok_is(tv, i - 1, ">")))) return 0;
    after = type_end(tv, i + 1, close);
    return after == close && (tok_is_word(tv, close + 1) || tv->v[close + 1].kind == TK_NUMBER || tok_is(tv, close + 1, "(") || tok_is(tv, close + 1, "&")) &&
           !tok_is(tv, close + 1, "const") && !tok_is(tv, close + 1, "noexcept");
}

/* Constructs that are refused whatever their types. */
static void check_token(const IR *ir, size_t i) {
    const TokenVec *tv = &ir->tokens;
    const char *t = tok_text(tv, i);
    const Forbidden *f;
    if (tok_is_word(tv, i)) {
        int member = i > 0 && (tok_is(tv, i - 1, ".") || tok_is(tv, i - 1, "->") || tok_is(tv, i - 1, "?->"));
        int deleted = tok_is(tv, i, "delete") && i > 0 && tok_is(tv, i - 1, "="); /* f() = delete; */
        if (!deleted && !(i > 0 && tok_is(tv, i - 1, "operator")) && (f = find_forbidden(forbidden_words, t)) != NULL)
            ir_die_at(ir, i, "'%s' is not allowed in safe code: %s", t, f->advice);
        if (!member && tok_is(tv, i + 1, "(") && (f = find_forbidden(forbidden_functions, t)) != NULL &&
            !(i > 1 && tok_is(tv, i - 1, "::") && tok_is_ident(tv, i - 2) && !tok_is(tv, i - 2, "std")))
            ir_die_at(ir, i, "'%s' is not allowed in safe code: %s", t, f->advice);
        if (!strcmp(t, "static_cast")) {
            size_t close = tok_template_close(tv, i + 1, tv->n - 1);
            if (close != TOK_NONE && tok_is(tv, close - 1, "*"))
                ir_die_at(ir, i, "a static_cast to a pointer is not allowed in safe code: use dynamic_cast");
            if (close != TOK_NONE && tok_is(tv, close - 1, "&"))
                ir_die_at(ir, i, "a static_cast to a reference is not allowed in safe code: use dynamic_cast");
        }
    } else if (tok_is(tv, i, "(") && is_pointer_cast(tv, i))
        ir_die_at(ir, i, "a cast to a pointer is not allowed in safe code");
}

/* ------------------------------------------------------------------------- */
/* Checked expressions                                                        */
/* ------------------------------------------------------------------------- */

/* Marks a..b as an expression to verify. */
static int64_t add_check(IR *ir, SafeCheck what, size_t a, size_t b) {
    int64_t body = enclosing_body(ir, a), n = ir_add_node(ir, N_SAFE_CHECK, a, b, body >= 0 ? body : 0);
    ir->nodes[n].aux = what;
    ir_add_child(ir, body >= 0 ? body : 0, n);
    return n;
}

/* The rest of a `?->` chain works on a lambda parameter: it cannot be wrapped. */
static size_t operand_start(const IR *ir, size_t last, size_t first, size_t at) {
    size_t s = tok_postfix_start(&ir->tokens, last, first);
    if (s > first && tok_is(&ir->tokens, s - 1, "?->"))
        ir_die_at(ir, at, "this cannot be checked after '?->' in safe code: store the result of '?->' in a variable first");
    return s;
}

/* Types that are certainly not pointers. */
static int is_arithmetic(const IR *ir, size_t a, size_t b) {
    static const char *const words[] = { "const", "volatile", "static", "int", "char", "bool", "float", "double", "long", "short", "unsigned", "signed",
        "size_t", "std::size_t", "int8_t", "int16_t", "int32_t", "int64_t", "uint8_t", "uint16_t", "uint32_t", "uint64_t",
        "std::string", "std::string_view", "string", NULL };
    TypeRef t;
    char *p;
    int ok = 1;
    if (a == b && ir->tokens.v[a].kind == TK_NUMBER) return 1;
    if (b >= a + 4 && tok_is(&ir->tokens, b, ")") && (tok_is(&ir->tokens, b - 2, "size") || tok_is(&ir->tokens, b - 2, "length"))) return 1;
    if (!expr_type(ir, a, b, &t)) return 0;
    for (p = strtok(t.text.data, " &"); p && ok; p = strtok(NULL, " &")) {
        size_t k;
        for (k = 0; words[k] && strcmp(words[k], p); ++k) {}
        if (!words[k]) ok = 0;
    }
    type_ref_free(&t);
    return ok;
}

static int is_prefix_operator(const TokenVec *tv, size_t i) {
    static const char *const ops[] = { "*", "&", "-", "+", "!", "~", "++", "--", NULL };
    return tok_is_any(tv, i, ops) && !(i > 0 && is_operand_before(tv, i - 1));
}

/* Last token of the unary expression starting at i: -a.b, *p, (int)x */
static size_t unary_end(const TokenVec *tv, size_t i, size_t last) {
    for (;;) {
        while (i < last && is_prefix_operator(tv, i)) i++;
        if (tok_is(tv, i, "(")) { /* a cast */
            size_t m = tok_match(tv, i);
            if (m != TOK_NONE && m < last && (tok_is_word(tv, m + 1) || tv->v[m + 1].kind == TK_NUMBER)) { i = m + 1; continue; }
        }
        i = tok_postfix_end(tv, i, last);
        if (tok_is(tv, i + 1, "<")) { /* variable template: zero<int> */
            size_t m = tok_template_close(tv, i + 1, last);
            if (m != TOK_NONE) return m;
        }
        return i;
    }
}

/* a + b, a - b */
static void check_sum(IR *ir, size_t i, size_t first, size_t last) {
    const TokenVec *tv = &ir->tokens;
    size_t left = tok_postfix_start(tv, i - 1, first), right_end, r = i + 1, k;
    int64_t n;
    while (left > first + 1 && tok_is(tv, left - 1, "?->")) left = tok_postfix_start(tv, left - 2, first);
    while (left > first && is_prefix_operator(tv, left - 1)) left--;
    while (r < last && is_prefix_operator(tv, r)) r++;
    if (tok_is(tv, r, "[") || tv->v[r].kind == TK_INTERP_BEGIN || tok_is(tv, r, "match")) return;
    right_end = unary_end(tv, i + 1, last);
    if (is_arithmetic(ir, left, i - 1) && is_arithmetic(ir, i + 1, right_end)) return;
    /* the right operand is written in a decltype: no lambda there in C++17 */
    for (k = i + 1; k <= right_end; ++k)
        if (tok_is(tv, k, "?->") || tok_is(tv, k, "??") || tok_is(tv, k, "match") || (tok_is(tv, k, "[") && !is_operand_before(tv, k - 1))) return;
    n = add_check(ir, SC_SUM, left, i - 1);
    ir->nodes[n].tok_a = i + 1;
    ir->nodes[n].tok_b = right_end;
}

/* a[i]. Also written with brackets: lambdas, `int a[3]` and `new T[n]`,
   which are not concerned. */
static void check_subscript(IR *ir, size_t i, size_t first) {
    const TokenVec *tv = &ir->tokens;
    size_t close = tok_match(tv, i), s, next = i + 1, a, b, count = 0;
    int64_t n;
    if (close == TOK_NONE || close == i + 1 || !is_operand_before(tv, i - 1)) return; /* lambda, T[] */
    s = operand_start(ir, i - 1, first, i);
    if (s > 0 && ((tok_is_word(tv, s - 1) && !starts_expression(tv, s - 1)) || tok_is(tv, s - 1, ">"))) return; /* int a[3] */
    while (tok_next_item(tv, &next, close - 1, 1, &a, &b)) count++;
    if (count != 1) return;
    n = add_check(ir, SC_INDEX, s, close);
    ir->nodes[n].tok_a = i;
}

/* Finds the operation that starts or is centred on token i, and the operand
   to verify. */
static void add_checks(IR *ir, size_t i, size_t first, size_t last) {
    static const char *const ends_of_containers[] = { "front", "back", "pop_back", "pop_front", "pop", "top", NULL };
    const TokenVec *tv = &ir->tokens;
    if (tok_is(tv, i, "[")) check_subscript(ir, i, first);
    else if (tok_is(tv, i, "->") && i > first && is_operand_before(tv, i - 1)) {
        size_t open = tok_is(tv, i - 1, ")") ? tok_match(tv, i - 1) : TOK_NONE;
        if (open != TOK_NONE && open > 0 && tok_is(tv, open - 1, "]")) return; /* [](int a) -> int */
        if (tok_is(tv, i - 1, "this") || tok_is(tv, i + 1, "get_member")) return;
        add_check(ir, SC_DEREF, operand_start(ir, i - 1, first, i), i - 1);
    } else if (tok_is(tv, i, "*") && is_prefix_operator(tv, i) && !tok_is(tv, i + 1, "this") && !(tok_is_word(tv, i - 1) && !starts_expression(tv, i - 1)) &&
               !tok_is(tv, i - 1, ">") && !tok_is(tv, i - 1, "::")) {
        size_t s = i + 1;
        while (s < last && is_prefix_operator(tv, s)) s++;
        if (tok_is(tv, s, ")") || tok_is(tv, s, ",") || tok_is(tv, s, ">")) return; /* a type */
        add_check(ir, SC_DEREF, i + 1, unary_end(tv, i + 1, last));
    } else if (tok_is(tv, i, "++") || tok_is(tv, i, "--")) {
        size_t a = i + 1, b;
        if (i > first && is_operand_before(tv, i - 1)) {
            a = tok_postfix_start(tv, i - 1, first);
            b = i - 1;
            if (a > first && tok_is(tv, a - 1, "?->")) return;
        }
        else b = unary_end(tv, a, last);
        if (!is_arithmetic(ir, a, b)) add_check(ir, SC_NO_POINTER, a, b);
    } else if (tok_is(tv, i, "+=") || tok_is(tv, i, "-=")) {
        size_t a = tok_postfix_start(tv, i - 1, first);
        if (a > first && tok_is(tv, a - 1, "?->")) return;
        while (a > first && is_prefix_operator(tv, a - 1)) a--;
        if (!is_arithmetic(ir, a, i - 1)) add_check(ir, SC_NO_POINTER, a, i - 1);
    } else if ((tok_is(tv, i, "+") || tok_is(tv, i, "-")) && i > first && is_operand_before(tv, i - 1)) check_sum(ir, i, first, last);
    else if (tok_is_any(tv, i, ends_of_containers) && i > first && (tok_is(tv, i - 1, ".") || tok_is(tv, i - 1, "?->")) && tok_is(tv, i + 1, "(") && tok_is(tv, i + 2, ")"))
        add_check(ir, SC_NON_EMPTY, operand_start(ir, tok_is(tv, i - 1, "?->") ? i : i - 2, first, i), i - 2);
}

/* ------------------------------------------------------------------------- */
/* Variables                                                                  */
/* ------------------------------------------------------------------------- */

static int is_view_type(const TokenVec *tv, size_t a, size_t b) {
    for (; a <= b; ++a) if (tok_is(tv, a, "string_view") || tok_is(tv, a, "span")) return !tok_is(tv, a + 1, "::");
    return 0;
}

static int range_has(const TokenVec *tv, size_t a, size_t b, const char *word) {
    for (; a <= b; ++a) if (tok_is(tv, a, word)) return 1;
    return 0;
}

/* Marks the tokens of the declarators, which are not expressions. */
static void check_declaration(IR *ir, size_t a, size_t b, uint8_t *type_tokens) {
    const TokenVec *tv = &ir->tokens;
    LocalVar *vars;
    size_t n = local_variables(tv, a, b, &vars), k, i;
    for (k = 0; k < n; ++k) {
        const LocalVar *v = &vars[k];
        size_t from = k ? vars[k - 1].last + 1 : a, declarator_end = v->init_a <= v->init_b ? v->init_a - 1 : v->last;
        int view = !v->pointer && !v->reference && is_view_type(tv, v->type_a, v->type_b);
        if (range_has(tv, v->type_a, v->type_b, "extern")) break;
        for (i = from; i < declarator_end || (i == declarator_end && v->init_a > v->init_b); ++i) type_tokens[i] = 1;
        if (v->init_a <= v->init_b) {
            if (view && !v->range_for && !tok_is(tv, v->init_a, "{")) {
                size_t next = v->init_a, s, e, count = 0;
                while (tok_next_item(tv, &next, v->init_b, 1, &s, &e)) count++;
                if (count == 1) add_check(ir, SC_VIEW, v->init_a, v->init_b);
            }
        } else if (v->last == v->name || tok_is(tv, v->last, "]")) {
            if (v->reference) continue; /* an error in C++ */
            if (!range_has(tv, v->type_a, v->type_b, "static") && !range_has(tv, v->type_a, v->type_b, "thread_local")) add_check(ir, SC_INIT, v->last, v->last);
        }
    }
    free(vars);
}

/* Fields of numeric or pointer type of a safe class start at zero. */
static void check_field(IR *ir, const IRNode *f) {
    static const char *const words[] = { "int", "char", "bool", "float", "double", "long", "short", "unsigned", "signed", "size_t", NULL };
    const TokenVec *tv = &ir->tokens;
    size_t i, last = (size_t)f->last_tok, name = TOK_NONE;
    int plain = 0;
    if ((f->flags & (NF_HAS_INITIALIZER | NF_EXTERNAL_DECL)) || !f->name || !f->type || strchr(f->type, '&') || strstr(f->type, "static") || strchr(f->type, '(')) return;
    for (i = (size_t)f->first_tok; i <= last; ++i) if (tok_is(tv, i, f->name)) name = i;
    if (name == TOK_NONE || name == 0) return;
    if (strchr(f->type, '*')) plain = 1;
    else if (!strchr(f->type, '<'))
        for (i = 0; words[i]; ++i) {
            const char *hit = strstr(f->type, words[i]), *end = hit ? hit + strlen(words[i]) : NULL;
            if (hit && !isalnum((unsigned char)*end) && *end != '_' && (hit == f->type || !(isalnum((unsigned char)hit[-1]) || hit[-1] == '_'))) plain = 1;
        }
    while (tok_is(tv, name + 1, "[")) name = tok_match(tv, name + 1);
    if (plain && (tok_is(tv, name + 1, ";") || tok_is(tv, name + 1, ","))) add_check(ir, SC_INIT, name, name);
}

/* Statement (or for header part) starting at a: its last token before `;`. */
static size_t statement_end(const TokenVec *tv, size_t a, size_t limit) {
    size_t i;
    for (i = a; i <= limit; ++i) {
        size_t m;
        if (tok_is(tv, i, ";") || tok_is(tv, i, "}") || tok_is(tv, i, ")")) return i;
        m = tok_match(tv, i);
        if (m != TOK_NONE && m > i) i = m;
    }
    return limit;
}

static int is_statement_start(const TokenVec *tv, size_t i) {
    static const char *const headers[] = { "for", "if", "while", "switch", "constexpr", NULL };
    size_t j = i - 1;
    if (tok_is(tv, j, ";") || tok_is(tv, j, "{") || tok_is(tv, j, "}") || tok_is(tv, j, ":") || tv->v[j].kind == TK_PP) return 1;
    return tok_is(tv, j, "(") && j > 0 && tok_is_any(tv, j - 1, headers);
}

/* ------------------------------------------------------------------------- */
/* Data races                                                                 */
/* ------------------------------------------------------------------------- */

/* Variables declared in a..b, names separated and surrounded by spaces. */
static void names_declared(const TokenVec *tv, size_t a, size_t b, Str *names) {
    size_t i, k, n;
    for (i = a; i <= b; ++i) {
        LocalVar *vars;
        if (i > a && !is_statement_start(tv, i)) continue;
        n = local_variables(tv, i, statement_end(tv, i, b) - 1, &vars);
        for (k = 0; k < n; ++k) { str_ch(names, ' '); str_put(names, tok_text(tv, vars[k].name)); str_ch(names, ' '); }
        free(vars);
    }
}

/* Is `name` in the list made by names_declared? */
static int has_name(const Str *names, const char *name) {
    const char *hit = names->data;
    size_t n = strlen(name);
    while (hit && (hit = strstr(hit, name)) != NULL) {
        if (hit > names->data && hit[-1] == ' ' && hit[n] == ' ') return 1;
        hit++;
    }
    return 0;
}

/* Several threads run a..b: what is declared outside can only be read, unless
   it is atomic, locked, or an element chosen by the loop variable. */
static void check_shared_writes(const IR *ir, const IRNode *node, const uint8_t *safe) {
    static const char *const changing[] = { "push_back", "emplace_back", "push_front", "insert", "emplace", "erase", "clear", "resize", "reserve", "assign",
        "append", "pop_back", "pop_front", "pop", "push", "reset", "swap", NULL };
    const TokenVec *tv = &ir->tokens;
    size_t a = (size_t)node->tok_a, b = (size_t)node->tok_b, i;
    Str inner, loop;
    str_init(&inner);
    str_init(&loop);
    if (node->kind == N_PARALLEL_FOR) names_declared(tv, (size_t)node->first_tok + 3, a - 2, &loop);
    names_declared(tv, tok_is(tv, a, "{") ? a + 1 : a, b, &inner);
    for (i = a; i <= b; ++i) {
        const char *name = tok_text(tv, i);
        size_t end, k;
        int element = 0, written;
        TypeRef type;
        if (!safe[i]) continue;
        if (tok_is(tv, i, "lock") && tok_is(tv, i + 1, "(") && tok_match(tv, i + 1) != TOK_NONE && tok_is(tv, tok_match(tv, i + 1) + 1, "{")) {
            i = tok_match(tv, tok_match(tv, i + 1) + 1);
            continue;
        }
        if (!tok_is_ident(tv, i) || (i > 0 && (tok_is(tv, i - 1, ".") || tok_is(tv, i - 1, "->") || tok_is(tv, i - 1, "::"))) || tok_is(tv, i + 1, "::") ||
            has_name(&inner, name) || has_name(&loop, name)) continue;
        /* the whole name: x, x.y, x[i].y */
        for (end = i;;) {
            if (tok_is(tv, end + 1, "[")) {
                size_t close = tok_match(tv, end + 1);
                for (k = end + 2; k < close; ++k) if (tok_is_ident(tv, k) && (has_name(&loop, tok_text(tv, k)) || has_name(&inner, tok_text(tv, k)))) element = 1;
                end = close;
            } else if ((tok_is(tv, end + 1, ".") || tok_is(tv, end + 1, "->")) && tok_is_ident(tv, end + 2) && !tok_is(tv, end + 3, "(")) end += 2;
            else break;
        }
        written = tok_is_assign_op(tv, end + 1) || tok_is(tv, end + 1, "++") || tok_is(tv, end + 1, "--") || tok_is(tv, i - 1, "++") || tok_is(tv, i - 1, "--") ||
                  (tok_is(tv, end + 1, ".") && tok_is_any(tv, end + 2, changing) && tok_is(tv, end + 3, "("));
        if (!written || element || !variable_is_visible(ir, i, name)) continue;
        if (tok_is(tv, end + 1, "=") && i > 0 && (tok_is(tv, i - 1, "(") || tok_is(tv, i - 1, ","))) continue; /* named argument */
        if (expr_type(ir, i, end, &type)) {
            int atomic = strstr(type.text.data, "atomic") != NULL;
            type_ref_free(&type);
            if (atomic) continue;
        }
        ir_die_at(ir, i, "'%s' is modified by several threads: use lock, std::atomic, or %s", name,
                  node->kind == N_PARALLEL_FOR ? "stde::parallel_reduce" : "the result of the task");
    }
    str_free(&inner);
    str_free(&loop);
}

/* ------------------------------------------------------------------------- */
/* Whole file                                                                 */
/* ------------------------------------------------------------------------- */

/* For each token, does it belong to safe code? NULL when the file has none. */
static uint8_t *safe_tokens(const IR *ir) {
    uint8_t *safe = NULL;
    size_t i;
    for (i = 0; i < ir->node_count; ++i) { /* an inner word comes after the outer one */
        const IRNode *n = &ir->nodes[i];
        if (n->kind != N_SAFE || (n->flags & NF_EXTERNAL_DECL)) continue;
        if (!safe) safe = (uint8_t *)xcalloc(ir->tokens.n + 1, 1);
        if (n->tok_a <= n->tok_b) memset(safe + n->tok_a, (int)n->aux, (size_t)(n->tok_b - n->tok_a + 1));
    }
    return safe;
}

/* sizeof(...), decltype(...): not evaluated. */
static int is_unevaluated(const TokenVec *tv, size_t i) {
    static const char *const words[] = { "sizeof", "decltype", "alignof", "typeid", "noexcept", "static_assert", "requires", "alignas", NULL };
    return tok_is_any(tv, i, words);
}

/* Tokens of class bodies that are not in a method. */
static uint8_t *member_tokens(const IR *ir) {
    uint8_t *members = (uint8_t *)xcalloc(ir->tokens.n + 1, 1);
    size_t i;
    for (i = 0; i < ir->node_count; ++i) { /* inner nodes come after outer ones */
        const IRNode *n = &ir->nodes[i];
        int cls = is_class_kind(n->kind);
        if ((n->flags & NF_EXTERNAL_DECL) || n->tok_b == UINT64_MAX || n->tok_b > n->last_tok) continue;
        if (!cls && n->kind != N_METHOD && n->kind != N_CONSTRUCTOR && n->kind != N_DESTRUCTOR && n->kind != N_OPERATOR_FUNCTION &&
            n->kind != N_FUNCTION && n->kind != N_PROPERTY_GET && n->kind != N_PROPERTY_SET) continue;
        memset(members + (cls || n->tok_a == UINT64_MAX ? n->tok_b : n->tok_a), cls, (size_t)(n->last_tok - (cls || n->tok_a == UINT64_MAX ? n->tok_b : n->tok_a) + 1));
    }
    return members;
}

/* One pass over the safe tokens. type_tokens marks those that belong to
   types and declarators: in `int* p`, `*` is not a dereference. */
static void check_code(IR *ir, const uint8_t *safe) {
    const TokenVec *tv = &ir->tokens;
    uint8_t *type_tokens = (uint8_t *)xcalloc(tv->n + 1, 1), *members = member_tokens(ir);
    size_t i, k, n = ir->node_count;
    /* parameter lists declare, they compute nothing */
    for (k = 0; k < n; ++k) {
        const IRNode *f = &ir->nodes[k];
        if (f->tok_a == UINT64_MAX || (f->flags & NF_EXTERNAL_DECL)) continue;
        if (f->kind == N_FUNCTION || f->kind == N_METHOD || f->kind == N_CONSTRUCTOR || f->kind == N_OPERATOR_FUNCTION) {
            size_t close = tok_match(tv, (size_t)f->tok_a);
            if (close != TOK_NONE) memset(type_tokens + f->tok_a, 1, close - (size_t)f->tok_a + 1);
        }
    }
    for (i = 1; i + 1 < tv->n; ++i) {
        int64_t body;
        size_t first, last, close;
        if (!safe[i] || tv->v[i].kind == TK_PP) continue;
        check_token(ir, i);
        if (members[i]) continue;
        body = enclosing_body(ir, i);
        if (body < 0) continue;
        first = ir->nodes[body].tok_a != UINT64_MAX ? (size_t)ir->nodes[body].tok_a : (size_t)ir->nodes[body].first_tok;
        last = (size_t)ir->nodes[body].last_tok;
        if (is_unevaluated(tv, i) && tok_is(tv, i + 1, "(")) { memset(type_tokens + i, 1, tok_match(tv, i + 1) - i + 1); continue; }
        if (tok_is(tv, i, "<") && (close = tok_template_close(tv, i, last)) != TOK_NONE) memset(type_tokens + i, 1, close - i + 1);
        if (tok_is(tv, i, "[") && !is_operand_before(tv, i - 1) && (close = tok_match(tv, i)) != TOK_NONE) { /* lambda or attribute */
            type_tokens[i] = 1;
            if (tok_is(tv, close + 1, "(")) memset(type_tokens + close + 1, 1, tok_match(tv, close + 1) - close);
        }
        if (type_tokens[i]) continue;
        if (is_statement_start(tv, i) && i > first) {
            size_t end = statement_end(tv, i, last);
            if (end > i) check_declaration(ir, i, end - 1, type_tokens);
        }
        if (!type_tokens[i]) add_checks(ir, i, first, last);
    }
    for (k = 0; k < n; ++k) { /* the memory of a graphics card is not checked */
        const IRNode *node = &ir->nodes[k];
        if (node->flags & NF_EXTERNAL_DECL) continue;
        if (node->kind == N_GPU_FOR && safe[node->first_tok]) ir_die_at(ir, node->first_tok, "a gpu for cannot be checked: write it in an 'unsafe { }' block");
        if (node->kind == N_DECORATOR && (node->flags & NF_DECORATOR_GPU) && safe[ir->nodes[node->aux].last_tok])
            ir_die_at(ir, node->first_tok, "a safe function cannot be @gpu: its accesses would not be checked there");
    }
    for (k = 0; k < n; ++k) {
        const IRNode *task = &ir->nodes[k];
        if ((task->kind == N_PARALLEL_FOR || (task->kind == N_SPAWN && !tok_is(tv, (size_t)task->tok_b, ")"))) && !(task->flags & NF_EXTERNAL_DECL) &&
            safe[task->first_tok]) check_shared_writes(ir, task, safe);
    }
    for (k = 0; k < n; ++k)
        if (ir->nodes[k].kind == N_FIELD_DECL && !(ir->nodes[k].flags & NF_EXTERNAL_DECL) && ir->nodes[k].parent >= 0 && ir->nodes[ir->nodes[k].parent].kind != N_UNION && safe[ir->nodes[k].first_tok]) {
            IRNode field = ir->nodes[k];
            check_field(ir, &field);
        }
    free(type_tokens);
    free(members);
}

void resolve_safety(IR *ir) {
    uint8_t *safe = safe_tokens(ir);
    if (!safe) return;
    check_code(ir, safe);
    check_borrows(ir, safe);
    free(safe);
}
