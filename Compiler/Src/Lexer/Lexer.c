/*
 * Lexer/Lexer.c
 *
 * Lossless C++ / CXXE lexer. Each token keeps the exact whitespace and
 * comments in front of it, so concatenating trivia + text of every token
 * gives the source back byte for byte.
 */

#include "Core/Common.h"
#include "Lexer/Lexer.h"
#include "Core/Memory.h"
#include "Lexer/Token.h"

/* Nesting of $"...{expr}..." strings: each entry counts the braces opened
   inside the current expression. */
#define INTERP_MAX_DEPTH 32

typedef struct {
    const uint8_t *src;
    size_t n;
    size_t i;            /* read position */
    uint32_t line, col;  /* position of src[i], 1-based */
    size_t trivia_start;
    int interp_braces[INTERP_MAX_DEPTH];
    int interp_depth;
    TokenVec *out;
} Lexer;

static void token_push(TokenVec *tv, Token t) {
    if (tv->n == tv->cap) {
        tv->cap = tv->cap ? tv->cap * 2 : ARRAY_GROW_MIN;
        tv->v = (Token *)xrealloc(tv->v, tv->cap * sizeof(*tv->v));
    }
    tv->v[tv->n++] = t;
}

static int is_ident_start_c(unsigned char c) {
    return c == '_' || isalpha(c) || c >= 0x80;
}

static int is_ident_continue_c(unsigned char c) {
    return c == '_' || isalnum(c) || c >= 0x80;
}

static unsigned char peek(const Lexer *lx, size_t k) {
    return lx->i + k < lx->n ? lx->src[lx->i + k] : 0;
}

static void advance(Lexer *lx, size_t count) {
    while (count-- && lx->i < lx->n) {
        if (lx->src[lx->i++] == '\n') { lx->line++; lx->col = 1; }
        else lx->col++;
    }
}

static int is_prefix_of(const char *op, const uint8_t *p, size_t rem) {
    size_t len = strlen(op);
    return len <= rem && memcmp(p, op, len) == 0;
}

/* Longest punctuator at p. `>>` is split by the parser helpers when it closes
   two template argument lists. */
static size_t punct_length(const uint8_t *p, size_t rem) {
    static const char *const ops[] = {
        "<=>", "...", "<<=", ">>=", "->*", "?->",
        "::", "->", ".*", "++", "--", "&&", "||", "<<", ">>", "<=", ">=",
        "==", "!=", "+=", "-=", "*=", "/=", "%=", "&=", "|=", "^=", "##",
        "??", "=>", NULL
    };
    size_t i;
    for (i = 0; ops[i]; ++i) if (is_prefix_of(ops[i], p, rem)) return strlen(ops[i]);
    return 1;
}

/* Skips whitespace and comments (they become the next token's trivia). */
static void skip_trivia(Lexer *lx) {
    while (lx->i < lx->n) {
        unsigned char c = peek(lx, 0);
        if (isspace(c)) advance(lx, 1);
        else if (c == '\\' && (peek(lx, 1) == '\n' || (peek(lx, 1) == '\r' && peek(lx, 2) == '\n'))) advance(lx, 2);
        else if (c == '/' && peek(lx, 1) == '/') {
            while (lx->i < lx->n && peek(lx, 0) != '\n') advance(lx, 1);
        } else if (c == '/' && peek(lx, 1) == '*') {
            advance(lx, 2);
            while (lx->i < lx->n && !(peek(lx, 0) == '*' && peek(lx, 1) == '/')) advance(lx, 1);
            advance(lx, 2);
        } else break;
    }
}

/* "..." or '...': stops after the closing quote (or at the end of the line,
   where an unterminated literal is left for the C++ compiler to report). */
static void lex_quoted(Lexer *lx, unsigned char quote) {
    advance(lx, 1);
    while (lx->i < lx->n) {
        unsigned char c = peek(lx, 0);
        if (c == '\\' && lx->i + 1 < lx->n) { advance(lx, 2); continue; }
        if (c == '\n') return;
        advance(lx, 1);
        if (c == quote) return;
    }
}

/* A directive starts with a '#' that is the first non-blank byte of its line
   and runs to the end of the (backslash-continued) line. */
static int at_directive(const Lexer *lx) {
    size_t q = lx->i;
    if (peek(lx, 0) != '#') return 0;
    while (q > 0 && lx->src[q - 1] != '\n') {
        q--;
        if (!isspace(lx->src[q])) return 0;
    }
    return 1;
}

/* A preprocessor directive is a single token, with its continuation lines. */
static void lex_directive(Lexer *lx) {
    int line_comment = 0;
    while (lx->i < lx->n && peek(lx, 0) != '\n') {
        if (peek(lx, 0) == '\\' && peek(lx, 1) == '\n') advance(lx, 2);
        else if (peek(lx, 0) == '\\' && peek(lx, 1) == '\r' && peek(lx, 2) == '\n') advance(lx, 3);
        else if (peek(lx, 0) == '"') lex_quoted(lx, '"');
        else if (peek(lx, 0) == '/' && peek(lx, 1) == '/') line_comment = 1, advance(lx, 2);
        else if (!line_comment && peek(lx, 0) == '/' && peek(lx, 1) == '*') {
            advance(lx, 2);
            while (lx->i < lx->n && !(peek(lx, 0) == '*' && peek(lx, 1) == '/')) advance(lx, 1);
            advance(lx, 2);
        } else if (peek(lx, 0) == '\r' && peek(lx, 1) == '\n') break;
        else advance(lx, 1);
    }
}

/* R"delim( ... )delim" with lx->i on the opening quote. */
static void lex_raw_string(Lexer *lx) {
    size_t delim = lx->i + 1, dn = 0;
    while (delim + dn < lx->n && lx->src[delim + dn] != '(' && dn <= 16) dn++;
    advance(lx, dn + 2);
    while (lx->i < lx->n) {
        if (peek(lx, 0) == ')' && lx->i + dn + 1 < lx->n && memcmp(lx->src + lx->i + 1, lx->src + delim, dn) == 0 &&
            lx->src[lx->i + dn + 1] == '"') { advance(lx, dn + 2); return; }
        advance(lx, 1);
    }
}

/* Encoding prefix of a string or character literal: u8 u U L, optionally
   followed by R. Returns its length, 0 when the identifier is not a prefix. */
static size_t literal_prefix(const Lexer *lx, int *raw) {
    static const char *const prefixes[] = { "u8R", "uR", "UR", "LR", "R", "u8", "u", "U", "L", NULL };
    size_t k;
    for (k = 0; prefixes[k]; ++k) {
        size_t len = strlen(prefixes[k]);
        if (!is_prefix_of(prefixes[k], lx->src + lx->i, lx->n - lx->i)) continue;
        *raw = prefixes[k][len - 1] == 'R';
        if (peek(lx, len) == '"' || (!*raw && peek(lx, len) == '\'')) return len;
    }
    return 0;
}

/* A user-defined literal suffix ("x"sv, 'c'_x) belongs to its literal. */
static void lex_literal_suffix(Lexer *lx) {
    if (is_ident_start_c(peek(lx, 0))) while (is_ident_continue_c(peek(lx, 0))) advance(lx, 1);
}

/* C++ numbers: 1'000, 0x1p-3, 1.5e+3f. Precise validation is left to the C++
   compiler. */
static void lex_number(Lexer *lx) {
    size_t start = lx->i;
    while (lx->i < lx->n) {
        unsigned char c = peek(lx, 0), prev = lx->i > start ? lx->src[lx->i - 1] : 0;
        if (is_ident_continue_c(c) || c == '.') advance(lx, 1);
        else if (c == '\'' && is_ident_continue_c(peek(lx, 1)) && lx->i > start) advance(lx, 2);
        else if ((c == '+' || c == '-') && (prev == 'e' || prev == 'E' || prev == 'p' || prev == 'P')) {
            /* 0x1E+2 is an addition: 'e' is only an exponent in decimal. */
            int hex = lx->n - start > 1 && lx->src[start] == '0' && (lx->src[start + 1] | 32) == 'x';
            if (hex && (prev == 'e' || prev == 'E')) return;
            advance(lx, 1);
        } else return;
    }
}

/* Text of an interpolated string up to the next `{` expression or the closing
   quote. `{{` and `}}` are literal braces. Returns the token kind given
   whether this is the first piece. */
static uint32_t lex_interp_text(Lexer *lx, int first) {
    while (lx->i < lx->n) {
        unsigned char c = peek(lx, 0);
        if (c == '\\') { advance(lx, 2); continue; }
        if ((c == '{' && peek(lx, 1) == '{') || (c == '}' && peek(lx, 1) == '}')) { advance(lx, 2); continue; }
        if (c == '\n') break;
        advance(lx, 1);
        if (c == '{' && lx->interp_depth < INTERP_MAX_DEPTH) {
            lx->interp_braces[lx->interp_depth++] = 0;
            return first ? TK_INTERP_BEGIN : TK_INTERP_MID;
        }
        if (c == '"') break;
    }
    return first ? TK_STRING : TK_INTERP_END;
}

/* Reads one token. The longest operator wins: `?->` before `?`. */
static uint32_t lex_token(Lexer *lx) {
    unsigned char c = peek(lx, 0);
    size_t prefix;
    int raw = 0;
    if (at_directive(lx)) { lex_directive(lx); return TK_PP; }
    if (c == '$' && peek(lx, 1) == '"') { advance(lx, 2); return lex_interp_text(lx, 1); }
    if (lx->interp_depth) {
        int *braces = &lx->interp_braces[lx->interp_depth - 1];
        /* `}` or the `:` of a format spec (`{x:.2f}`) ends the embedded
           expression, so a conditional needs parentheses: `{(a ? b : c)}`. */
        if (*braces == 0 && (c == '}' || (c == ':' && peek(lx, 1) != ':'))) {
            if (c == ':') while (lx->i < lx->n && peek(lx, 0) != '}' && peek(lx, 0) != '"' && peek(lx, 0) != '\n') advance(lx, 1);
            if (peek(lx, 0) == '}') advance(lx, 1);
            lx->interp_depth--;
            return lex_interp_text(lx, 0);
        }
        if (c == '{' || c == '(' || c == '[') ++*braces;
        else if ((c == '}' || c == ')' || c == ']') && *braces) --*braces;
    }
    if (is_ident_start_c(c)) {
        prefix = literal_prefix(lx, &raw);
        if (prefix) {
            unsigned char quote = peek(lx, prefix);
            advance(lx, prefix);
            if (raw) lex_raw_string(lx); else lex_quoted(lx, quote);
            lex_literal_suffix(lx);
            return quote == '"' ? TK_STRING : TK_CHAR;
        }
        while (is_ident_continue_c(peek(lx, 0))) advance(lx, 1);
        return TK_IDENTIFIER;
    }
    if (isdigit(c) || (c == '.' && isdigit(peek(lx, 1)))) { lex_number(lx); return TK_NUMBER; }
    if (c == '"' || c == '\'') {
        lex_quoted(lx, c);
        lex_literal_suffix(lx);
        return c == '"' ? TK_STRING : TK_CHAR;
    }
    advance(lx, punct_length(lx->src + lx->i, lx->n - lx->i));
    return TK_PUNCT;
}

static char *copy_bytes(const Lexer *lx, size_t from, size_t to) {
    return xstrndup0((const char *)lx->src + from, to - from);
}

/* The last token is TK_EOF; its trivia holds what follows the last real
   token. */
void lex_cpp(const uint8_t *src, size_t n, TokenVec *out) {
    Lexer lx;
    memset(&lx, 0, sizeof(lx));
    lx.src = src;
    lx.n = n;
    lx.line = lx.col = 1;
    lx.out = out;
    /* A UTF-8 byte order mark is trivia. */
    if (n >= 3 && src[0] == 0xEF && src[1] == 0xBB && src[2] == 0xBF) lx.i = 3;
    for (;;) {
        Token t;
        memset(&t, 0, sizeof(t));
        t.match = TOKEN_NO_MATCH;
        skip_trivia(&lx);
        t.line = lx.line;
        t.column = lx.col;
        t.byte_start = lx.i;
        t.trivia = copy_bytes(&lx, lx.trivia_start, lx.i);
        t.kind = lx.i < n ? lex_token(&lx) : TK_EOF;
        t.byte_end = lx.i;
        t.text = copy_bytes(&lx, (size_t)t.byte_start, lx.i);
        lx.trivia_start = lx.i;
        token_push(out, t);
        if (t.kind == TK_EOF) break;
    }
    tokens_link_brackets(out);
}

/* ------------------------------------------------------------------------- */
/* Bracket matching                                                           */
/* ------------------------------------------------------------------------- */

typedef struct {
    size_t *v;
    size_t n, cap;
} IndexStack;

static void stack_push(IndexStack *s, size_t x) {
    if (s->n == s->cap) {
        s->cap = s->cap ? s->cap * 2 : 64;
        s->v = (size_t *)xrealloc(s->v, s->cap * sizeof(*s->v));
    }
    s->v[s->n++] = x;
}

static const char *directive_word(const char *text, size_t *len) {
    const char *p = text;
    while (*p == '#' || isspace((unsigned char)*p)) p++;
    *len = 0;
    while (isalpha((unsigned char)p[*len])) ++*len;
    return p;
}

/* Branches of one #if/#else group may each contain the opening bracket of the
   same construct. The bracket stack is restored at every #else/#elif so each
   branch is matched from the same state. */
typedef struct {
    size_t *saved;   /* open brackets at the #if */
    size_t saved_n;
} IfState;

/* Fills token.match, so that tok_match is immediate. In `#if A ( #else (
   #endif )`, only one branch counts: the state is restored at each branch. */
void tokens_link_brackets(TokenVec *tv) {
    IndexStack open;
    IfState *ifs = NULL;
    size_t if_n = 0, if_cap = 0, i;
    memset(&open, 0, sizeof(open));
    for (i = 0; i < tv->n; ++i) tv->v[i].match = TOKEN_NO_MATCH;
    for (i = 0; i < tv->n; ++i) {
        const Token *t = &tv->v[i];
        if (t->kind == TK_PP) {
            size_t wl;
            const char *w = directive_word(t->text, &wl);
            if (wl >= 2 && !strncmp(w, "if", 2)) {
                if (if_n == if_cap) {
                    if_cap = if_cap ? if_cap * 2 : 16;
                    ifs = (IfState *)xrealloc(ifs, if_cap * sizeof(*ifs));
                }
                ifs[if_n].saved_n = open.n;
                ifs[if_n].saved = (size_t *)xmalloc((open.n + 1) * sizeof(size_t));
                if (open.n) memcpy(ifs[if_n].saved, open.v, open.n * sizeof(size_t));
                if_n++;
            } else if (if_n && wl >= 2 && !strncmp(w, "el", 2)) {
                IfState *st = &ifs[if_n - 1];
                open.n = 0;
                { size_t k; for (k = 0; k < st->saved_n; ++k) stack_push(&open, st->saved[k]); }
            } else if (if_n && wl == 5 && !strncmp(w, "endif", 5)) {
                free(ifs[--if_n].saved);
            }
            continue;
        }
        if (t->kind != TK_PUNCT || t->text[1]) continue;
        switch (t->text[0]) {
        case '(': case '[': case '{':
            stack_push(&open, i);
            break;
        case ')': case ']': case '}': {
            char want = t->text[0] == ')' ? '(' : t->text[0] == ']' ? '[' : '{';
            size_t k = open.n;
            /* Recover from a missing closer by looking a little deeper. */
            while (k > 0 && tv->v[open.v[k - 1]].text[0] != want) k--;
            if (!k) break;
            tv->v[open.v[k - 1]].match = i;
            tv->v[i].match = open.v[k - 1];
            open.n = k - 1;
            break;
        }
        default:
            break;
        }
    }
    while (if_n) free(ifs[--if_n].saved);
    free(ifs);
    free(open.v);
}

void tokens_free(TokenVec *tv) {
    size_t i;
    for (i = 0; i < tv->n; ++i) {
        free(tv->v[i].trivia);
        free(tv->v[i].text);
    }
    free(tv->v);
    memset(tv, 0, sizeof(*tv));
}
