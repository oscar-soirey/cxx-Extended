/*
 * Lexer/Token.h
 *
 * Lossless token model: every byte of input (trivia included) is kept.
 */

#ifndef CXXE_LEXER_TOKEN_H
#define CXXE_LEXER_TOKEN_H

#include "Core/Common.h"

typedef enum {
    TK_EOF = 0,
    TK_IDENTIFIER,
    TK_NUMBER,
    TK_STRING,
    TK_CHAR,
    TK_PUNCT,
    TK_PP,
    /* Pieces of an interpolated string: $"a {x} b {y} c" is lexed as
       BEGIN `$"a {`, x, MID `} b {`, y, END `} c"`. The expressions in
       between are ordinary tokens. */
    TK_INTERP_BEGIN,
    TK_INTERP_MID,
    TK_INTERP_END
} TokenKind;

#define TOKEN_NO_MATCH UINT64_MAX

typedef struct {
    uint32_t kind;
    uint32_t line;
    uint32_t column;
    uint64_t byte_start;
    uint64_t byte_end;
    char *trivia;   /* exact whitespace/comments before token */
    char *text;     /* exact token bytes */
    int own;        /* first token of a declaration marked `own` (see Parser/ParseOwn.c) */
    uint64_t match; /* index of the matching bracket for ( ) [ ] { }, or TOKEN_NO_MATCH */
} Token;

typedef struct {
    Token *v;
    size_t n;
    size_t cap;
} TokenVec;

#endif /* CXXE_LEXER_TOKEN_H */
