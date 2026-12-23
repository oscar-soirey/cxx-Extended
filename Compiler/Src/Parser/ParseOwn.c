/*
 * Parser/ParseOwn.c
 *
 * The word `own` in front of a declaration:
 *
 *   own std::vector<int> data = load();
 *   void send(own Message message);
 *   struct File { own std::FILE* handle; };
 *
 * It is removed before parsing: the next token remembers it (Token.own), and
 * spaces replace it in the source. The rest of the compiler then sees an
 * ordinary declaration. Sema/Own.c applies the rules.
 */

#include "Core/Common.h"
#include "Parser/ParserInternal.h"
#include "Core/Memory.h"
#include "Lexer/Lexer.h"
#include "Lexer/TokenNav.h"
#include "Sema/TypeLookup.h"

/* `own Type name` followed by what ends a declarator. C++ never writes two
   names in a row after a type called own, so there is no ambiguity. */
static int is_own_word(const TokenVec *tv, size_t i) {
    static const char *const after_name[] = { ";", "=", "(", "{", ",", ")", ":", "[", NULL };
    size_t name;
    if (!tok_is(tv, i, "own") || tv->v[i].kind != TK_IDENTIFIER) return 0;
    name = type_end(tv, i + 1, tv->n - 1);
    if (name == TOK_NONE) return 0;
    if (tok_is(tv, name, "[") && tok_is_word(tv, name - 1)) return 0;
    if (tok_is(tv, name, "[")) return tok_match(tv, name) != TOK_NONE; /* own auto& [a, b] */
    return tok_is_ident(tv, name) && tok_is_any(tv, name + 1, after_name);
}

/* Its spaces go to the next token, so that no byte of the file is lost. */
static void remove_token(IR *ir, size_t i) {
    TokenVec *tv = &ir->tokens;
    Token *own = &tv->v[i], *next = own + 1;
    size_t before = strlen(own->trivia), length = strlen(own->text), after = strlen(next->trivia);
    char *trivia = (char *)xmalloc(before + length + after + 1);
    memcpy(trivia, own->trivia, before);
    memset(trivia + before, ' ', length);
    memcpy(trivia + before + length, next->trivia, after + 1);
    memset(ir->source + own->byte_start, ' ', length);
    free(next->trivia);
    next->trivia = trivia;
    next->own = 1;
    free(own->trivia);
    free(own->text);
    memmove(own, next, (tv->n - i - 1) * sizeof(*own));
    tv->n--;
}

void take_own_words(IR *ir) {
    size_t i;
    int found = 0;
    for (i = 0; i + 1 < ir->tokens.n; ++i) {
        if (!is_own_word(&ir->tokens, i) || (!found && is_macro_name(&ir->tokens, "own"))) continue;
        remove_token(ir, i);
        found = ir->has_own = 1;
    }
    if (found) tokens_link_brackets(&ir->tokens);
}
