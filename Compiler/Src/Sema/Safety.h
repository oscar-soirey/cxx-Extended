/*
 * Sema/Safety.h
 *
 * Rules of the code marked `safe`:
 *   Safety.c   forbidden constructs, and expressions to check at run time
 *   Borrow.c   use after move, references that outlive their object
 */

#ifndef CXXE_SEMA_SAFETY_H
#define CXXE_SEMA_SAFETY_H

#include "Core/Common.h"
#include "Ir/Ir.h"

/* Reports errors and adds the N_SAFE_CHECK nodes. Does nothing for a file
   without safe code. */
void resolve_safety(IR *ir);

/* Local variables declared by the statement a..b (tokens before its `;`). */
typedef struct {
    size_t type_a, type_b;  /* type, shared by the declarators */
    size_t name;
    size_t init_a, init_b;  /* initialiser, without `=` nor brackets; empty when init_a > init_b */
    size_t last;            /* last token of the declarator */
    int pointer, reference; /* `*`, `&` written in front of this name */
    int binding;            /* one of the names of `auto& [a, b]` */
    int range_for;          /* `T x : range`, the range being the initialiser */
} LocalVar;

/* Fills *out with the variables declared by a..b and returns their number, 0
   when it is not a declaration. Caller frees *out. */
size_t local_variables(const TokenVec *tv, size_t a, size_t b, LocalVar **out);

/* Is there a complete operand ending at i? Tells `a * b` from `*b`. */
int is_operand_before(const TokenVec *tv, size_t i);

/* Is the `[` at i a lambda? Then lambda_parts gives the braces of its body
   (TOK_NONE without one) and returns its last token. */
int is_lambda(const TokenVec *tv, size_t i);
size_t lambda_parts(const TokenVec *tv, size_t i, size_t last, size_t *open, size_t *close);

/* The same rules, everywhere, for the `own` variables only. own[i]: token i
   declares one. */
void check_own_moves(const IR *ir, const uint8_t *own);

/* Checks moves and borrows in the safe code. safe[i] tells whether token i
   belongs to it. */
void check_borrows(const IR *ir, const uint8_t *safe);

#endif /* CXXE_SEMA_SAFETY_H */
