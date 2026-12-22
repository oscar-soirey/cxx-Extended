/*
 * Sema/MatchArms.h
 *
 * Splits the body of a match into its arms.
 */

#ifndef CXXE_SEMA_MATCH_ARMS_H
#define CXXE_SEMA_MATCH_ARMS_H

#include "Core/Common.h"
#include "Ir/Ir.h"
#include "Lexer/TokenNav.h"

typedef struct {
    size_t pat_a, pat_b;     /* pattern, without `case` and without guard */
    size_t guard_a, guard_b; /* guard condition, TOK_NONE when absent */
    size_t body_a, body_b;   /* empty when body_a > body_b */
    int is_value, is_default;
    int is_copy;             /* same source as the next arm, for another type */
} MatchArm;

/* Arms of a N_MATCH_STMT, in order. Reports malformed ones. Caller frees. */
size_t match_arms(const IR *ir, const IRNode *node, MatchArm **out);

#endif /* CXXE_SEMA_MATCH_ARMS_H */
