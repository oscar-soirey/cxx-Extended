/*
 * Lexer/TokenNav.c
 *
 * Syntactic questions answered from tokens alone (see TokenNav.h).
 */

#include "Core/Common.h"
#include "Lexer/TokenNav.h"

const char *tok_text(const TokenVec *tv, size_t i) {
    return i < tv->n ? tv->v[i].text : "";
}

int tok_is(const TokenVec *tv, size_t i, const char *s) {
    return i < tv->n && strcmp(tv->v[i].text, s) == 0;
}

int tok_is_any(const TokenVec *tv, size_t i, const char *const *set) {
    for (; *set; ++set) if (tok_is(tv, i, *set)) return 1;
    return 0;
}

int is_cpp_keyword(const char *s) {
    static const char *const kws[] = {
        "alignas","alignof","and","and_eq","asm","auto","bitand","bitor","bool","break","case","catch",
        "char","char8_t","char16_t","char32_t","class","compl","concept","const","consteval","constexpr",
        "constinit","const_cast","continue","co_await","co_return","co_yield","decltype","default","delete",
        "do","double","dynamic_cast","else","enum","explicit","export","extern","false","float","for",
        "friend","goto","if","inline","int","long","mutable","namespace","new","noexcept","not","not_eq",
        "nullptr","operator","or","or_eq","private","protected","public","register","reinterpret_cast",
        "requires","return","short","signed","sizeof","static","static_assert","static_cast","struct",
        "switch","template","this","thread_local","throw","true","try","typedef","typeid","typename",
        "union","unsigned","using","virtual","void","volatile","wchar_t","while","xor","xor_eq",
        "__attribute__","__declspec",
        NULL
    };
    size_t i;
    for (i = 0; kws[i]; ++i) if (strcmp(kws[i], s) == 0) return 1;
    return 0;
}

int tok_is_word(const TokenVec *tv, size_t i) {
    return i < tv->n && tv->v[i].kind == TK_IDENTIFIER;
}

int tok_is_ident(const TokenVec *tv, size_t i) {
    return tok_is_word(tv, i) && !is_cpp_keyword(tv->v[i].text);
}

int tok_is_assign_op(const TokenVec *tv, size_t i) {
    static const char *const ops[] = { "=", "+=", "-=", "*=", "/=", "%=", "&=", "|=", "^=", "<<=", ">>=", NULL };
    return i < tv->n && tv->v[i].kind == TK_PUNCT && tok_is_any(tv, i, ops);
}

size_t tok_match(const TokenVec *tv, size_t i) {
    if (i >= tv->n || tv->v[i].match == TOKEN_NO_MATCH) return TOK_NONE;
    return (size_t)tv->v[i].match;
}

static int is_open_bracket(const TokenVec *tv, size_t i) {
    return tok_is(tv, i, "(") || tok_is(tv, i, "[") || tok_is(tv, i, "{");
}

static int is_close_bracket(const TokenVec *tv, size_t i) {
    return tok_is(tv, i, ")") || tok_is(tv, i, "]") || tok_is(tv, i, "}");
}

/* Casts and named templates take `<` right after a keyword. */
static int keyword_takes_template(const TokenVec *tv, size_t i) {
    static const char *const kws[] = { "static_cast", "dynamic_cast", "const_cast", "reinterpret_cast", "template", NULL };
    return tok_is_any(tv, i, kws);
}

/* `Name<` at a place where an expression cannot start: enable_if_t<A && B> */
static int in_declaration(const TokenVec *tv, size_t lt) {
    static const char *const before[] = { ";", "}", "{", ">", "static", "inline", "constexpr", "virtual", "friend", "explicit", "typename",
        "class", "struct", "public", "private", "protected", "const", NULL };
    size_t i = lt;
    if (tok_is(tv, lt - 1, "template")) return 1;
    do i--; while (i >= 2 && tok_is(tv, i - 1, "::") && i-- && tok_is_ident(tv, i - 1));
    return i == 0 || tok_is_any(tv, i - 1, before);
}

/* `<` is ambiguous in C++. Without knowing the types, decides from what is
   between it and the `>`: `a < b && c > d` contains an operator that has no
   place in template arguments. */
size_t tok_template_close(const TokenVec *tv, size_t i, size_t last) {
    static const char *const never[] = { ";", "&&", "||", "}", ")", "]", "?", "?->", "??", "+=", "-=", "<<", "{", NULL };
    size_t j;
    int depth = 0;
    if (!tok_is(tv, i, "<")) return TOK_NONE;
    if (i > 0 && !tok_is_ident(tv, i - 1) && !keyword_takes_template(tv, i - 1) && !tok_is(tv, i - 1, "operator") &&
        !tok_is(tv, i - 1, "]")) return TOK_NONE;
    for (j = i; j <= last && j < tv->n; ++j) {
        const char *t = tv->v[j].text;
        if (is_open_bracket(tv, j)) {
            size_t m = tok_match(tv, j);
            if (m == TOK_NONE || m > last) return TOK_NONE;
            j = m;
        } else if (!strcmp(t, "<")) depth++;
        else if (!strcmp(t, ">")) { if (--depth == 0) return j; }
        else if (!strcmp(t, ">>")) { depth -= 2; if (depth <= 0) return j; }
        /* `T&&` in an argument list is a type, `a < b && c > d` is not: a
           `&&` followed by `,` or `>` can only be a reference. */
        else if (!strcmp(t, "&&") && (tok_is(tv, j + 1, ",") || tok_is(tv, j + 1, ">") || tok_is(tv, j + 1, "...") || tok_is(tv, j + 1, "="))) continue;
        else if (tok_is_any(tv, j, never)) {
            if ((!strcmp(t, "&&") || !strcmp(t, "||")) && i > 0 && in_declaration(tv, i)) continue;
            return TOK_NONE;
        }
    }
    return TOK_NONE;
}

/* Walks back to the matching `<`, then checks the result with
   tok_template_close. */
size_t tok_template_open(const TokenVec *tv, size_t i, size_t first) {
    int depth = 0;
    size_t j = i;
    if (!tok_is(tv, i, ">") && !tok_is(tv, i, ">>")) return TOK_NONE;
    for (;; --j) {
        const char *t = tok_text(tv, j);
        if (is_close_bracket(tv, j)) {
            size_t m = tok_match(tv, j);
            if (m == TOK_NONE || m < first) return TOK_NONE;
            j = m;
        } else if (!strcmp(t, ">")) depth++;
        else if (!strcmp(t, ">>")) depth += 2;
        else if (!strcmp(t, "<")) {
            if (--depth == 0) return tok_template_close(tv, j, i) == i ? j : TOK_NONE;
        } else if (is_open_bracket(tv, j) || !strcmp(t, ";")) return TOK_NONE;
        if (j <= first || j == 0) return TOK_NONE;
    }
}

/* Start of the primary expression ending at `last` (no member access). */
static size_t primary_start(const TokenVec *tv, size_t last, size_t first) {
    size_t s = last;
    for (;;) {
        if (is_close_bracket(tv, s)) {
            size_t m = tok_match(tv, s), before;
            if (m == TOK_NONE || m < first) return s;
            s = m;
            if (s <= first) return s;
            before = s - 1;
            /* call, subscript, T{...}, f<T>(...), or lambda call */
            if (tok_is_ident(tv, before) || is_close_bracket(tv, before) || tok_is(tv, before, "this")) {
                /* `if (a) (b).c`: the first parentheses are a condition. */
                if (tok_is(tv, before, ")") && tok_is(tv, s, "(")) {
                    size_t cm = tok_match(tv, before);
                    if (cm != TOK_NONE && cm > first && tok_is_word(tv, cm - 1) && is_cpp_keyword(tok_text(tv, cm - 1))) return s;
                }
                if (tok_is(tv, before, "}")) return s; /* previous block */
                if (tok_is(tv, before, ")") && tok_is(tv, s, "{")) return s;
                s = before;
                continue;
            }
            if (tok_is(tv, before, ">") || tok_is(tv, before, ">>")) {
                size_t lt = tok_template_open(tv, before, first);
                if (lt != TOK_NONE && lt > first) { s = lt - 1; if (!tok_is_ident(tv, s)) return s; continue; }
            }
            return s;
        }
        /* qualified name: a::b::c or ::c */
        if (s > first && tok_is(tv, s - 1, "::")) {
            if (s - 1 > first && (tok_is_word(tv, s - 2) && !is_cpp_keyword(tok_text(tv, s - 2)))) { s -= 2; continue; }
            if (s - 1 > first && tok_is(tv, s - 2, ">")) {
                size_t lt = tok_template_open(tv, s - 2, first);
                if (lt != TOK_NONE && lt > first) { s = lt - 1; continue; }
            }
            return s - 1;
        }
        return s;
    }
}

/* Goes back over the primary expression, then over each `.` or `->` in front
   of it. */
size_t tok_postfix_start(const TokenVec *tv, size_t last, size_t first) {
    size_t s = primary_start(tv, last, first);
    while (s >= first + 2 && (tok_is(tv, s - 1, ".") || tok_is(tv, s - 1, "->"))) s = primary_start(tv, s - 2, first);
    return s;
}

/* Goes forward over calls, subscripts, members and template arguments. */
size_t tok_postfix_end(const TokenVec *tv, size_t i, size_t last) {
    size_t e = i, m;
    if (is_open_bracket(tv, i)) {
        m = tok_match(tv, i);
        if (m == TOK_NONE || m > last) return i;
        e = m;
    }
    while (e + 1 <= last) {
        if (tok_is(tv, e + 1, "(") || tok_is(tv, e + 1, "[")) {
            m = tok_match(tv, e + 1);
            if (m == TOK_NONE || m > last) return e;
            e = m;
        } else if (tok_is(tv, e + 1, "<")) {
            m = tok_template_close(tv, e + 1, last);
            /* Only a call or a scope makes `<` certain in an expression. */
            if (m == TOK_NONE || !(tok_is(tv, m + 1, "(") || tok_is(tv, m + 1, "::") || tok_is(tv, m + 1, "{"))) return e;
            e = m;
        } else if ((tok_is(tv, e + 1, ".") || tok_is(tv, e + 1, "->") || tok_is(tv, e + 1, "?->") || tok_is(tv, e + 1, "::")) && e + 2 <= last) {
            e += 2;
            if (tok_is(tv, e, "template") && e + 1 <= last) e++;
        } else if (tok_is(tv, e + 1, "++") || tok_is(tv, e + 1, "--")) e++;
        else break;
    }
    return e;
}

/* In an expression, `a < b, c > d`: an operand right after the `>` at m means
   the `<` ... `>` were comparisons. */
static int follows_comparison(const TokenVec *tv, size_t m) {
    return tok_is_ident(tv, m + 1) || (m + 1 < tv->n && tv->v[m + 1].kind == TK_NUMBER);
}

/* A `:` ends the expression, unless it belongs to a `?` met before. */
size_t tok_expr_end(const TokenVec *tv, size_t i, size_t last) {
    size_t j, conditional = 0;
    for (j = i; j <= last && j < tv->n; ++j) {
        uint32_t kind = tv->v[j].kind;
        if (kind == TK_INTERP_MID || kind == TK_INTERP_END) break;
        if (is_open_bracket(tv, j)) {
            size_t m = tok_match(tv, j);
            if (m == TOK_NONE || m > last) return last;
            j = m;
            continue;
        }
        if (tok_is(tv, j, "<")) {
            size_t m = tok_template_close(tv, j, last);
            if (m != TOK_NONE && !follows_comparison(tv, m)) { j = m; continue; }
        }
        if (is_close_bracket(tv, j) || tok_is(tv, j, ",") || tok_is(tv, j, ";")) break;
        if (tok_is(tv, j, "?")) conditional++;
        else if (tok_is(tv, j, ":")) { if (!conditional) break; conditional--; }
    }
    return j > i ? j - 1 : i;
}

/* True between `;`, `{` or `}` and `;`, or as the body of an if or a loop. */
int tok_is_statement(const TokenVec *tv, size_t a, size_t b) {
    if (!tok_is(tv, b + 1, ";")) return 0;
    if (a == 0) return 1;
    if (tok_is(tv, a - 1, ";") || tok_is(tv, a - 1, "{") || tok_is(tv, a - 1, "}") || tok_is(tv, a - 1, "else") ||
        tok_is(tv, a - 1, "do")) return 1;
    if (tok_is(tv, a - 1, ":")) {
        /* `case x:`/label, not the branch of a conditional expression. */
        size_t j = a - 1;
        while (j > 0 && !tok_is(tv, j - 1, ";") && !tok_is(tv, j - 1, "{") && !tok_is(tv, j - 1, "}"))
            if (tok_is(tv, --j, "?")) return 0;
        return 1;
    }
    if (tok_is(tv, a - 1, ")")) {
        static const char *const heads[] = { "if", "for", "while", "constexpr", NULL };
        size_t open = tok_match(tv, a - 1);
        return open != TOK_NONE && open > 0 && tok_is_any(tv, open - 1, heads);
    }
    return 0;
}

int tok_next_item(const TokenVec *tv, size_t *next, size_t b, int in_expr, size_t *item_a, size_t *item_b) {
    size_t i = *next, start = i;
    for (; i <= b && i < tv->n; ++i) {
        if (is_open_bracket(tv, i)) {
            size_t m = tok_match(tv, i);
            if (m != TOK_NONE && m <= b) i = m;
        } else if (tok_is(tv, i, "<")) {
            size_t m = tok_template_close(tv, i, b);
            if (m != TOK_NONE && !(in_expr && follows_comparison(tv, m))) i = m;
        } else if (tok_is(tv, i, ",")) {
            if (start < i) { *item_a = start; *item_b = i - 1; *next = i + 1; return 1; }
            start = i + 1;
        }
    }
    *next = b + 1;
    if (start > b || start >= tv->n) return 0;
    *item_a = start;
    *item_b = b;
    return 1;
}
