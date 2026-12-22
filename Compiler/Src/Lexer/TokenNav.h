/*
 * Lexer/TokenNav.h
 *
 * Syntactic questions answered from tokens alone: where an expression starts
 * or ends, which bracket closes another, whether `<` opens template arguments.
 * Shared by the parser, the semantic passes and the code generator.
 *
 * All positions are token indices; ranges are inclusive. TOK_NONE means "no
 * such token".
 */

#ifndef CXXE_LEXER_TOKEN_NAV_H
#define CXXE_LEXER_TOKEN_NAV_H

#include "Core/Common.h"
#include "Lexer/Token.h"

#define TOK_NONE SIZE_MAX

const char *tok_text(const TokenVec *tv, size_t i);      /* "" when out of range */
int tok_is(const TokenVec *tv, size_t i, const char *s);
int tok_is_any(const TokenVec *tv, size_t i, const char *const *set); /* NULL-terminated */
int tok_is_ident(const TokenVec *tv, size_t i);          /* identifier, keywords excluded */
int tok_is_word(const TokenVec *tv, size_t i);           /* identifier or keyword */
int tok_is_assign_op(const TokenVec *tv, size_t i);      /* = += -= ... */
int is_cpp_keyword(const char *s);

/* Partner of the bracket at i, or TOK_NONE when unbalanced. */
size_t tok_match(const TokenVec *tv, size_t i);
/* `<` at i: token closing the template argument list (`>` or `>>`), or
   TOK_NONE when `<` is a comparison. Never looks past `last`. */
size_t tok_template_close(const TokenVec *tv, size_t i, size_t last);
/* `>` or `>>` at i: the `<` opening the list it closes, or TOK_NONE. */
size_t tok_template_open(const TokenVec *tv, size_t i, size_t first);

/* First token of the postfix expression (`a::b(c)[d].e`) ending at `last`. */
size_t tok_postfix_start(const TokenVec *tv, size_t last, size_t first);
/* Last token of the postfix expression whose primary starts at i. */
size_t tok_postfix_end(const TokenVec *tv, size_t i, size_t last);
/* Last token of the assignment-expression starting at i: stops before a
   top-level `,` `;` `:` or closing bracket. */
size_t tok_expr_end(const TokenVec *tv, size_t i, size_t last);
/* Is the full expression a..b a statement of its own (its value is unused)? */
int tok_is_statement(const TokenVec *tv, size_t a, size_t b);

/* Walks the comma-separated items of a..b. `*next` starts at a; each call
   returns 1 and the item's range (empty items are skipped), then 0.
   `in_expr`: the items are call arguments, not declarations, so in
   `f(a < b, c > d)` the `<` is a comparison. */
int tok_next_item(const TokenVec *tv, size_t *next, size_t b, int in_expr, size_t *item_a, size_t *item_b);

#endif /* CXXE_LEXER_TOKEN_NAV_H */
