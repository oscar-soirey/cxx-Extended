/*
 * Sema/TypeLookup.h
 *
 * Light type inference on tokens and IR: enclosing functions and classes,
 * local declarations, types of simple expressions.
 *
 * It is deliberately partial. "Unknown" is always a valid answer: the emitter
 * then generates code that lets the C++ compiler decide.
 */

#ifndef CXXE_SEMA_TYPE_LOOKUP_H
#define CXXE_SEMA_TYPE_LOOKUP_H

#include "Core/Common.h"
#include "Core/StrBuf.h"
#include "Ir/Ir.h"

/* A type as written, and the scope in which its names are looked up. */
typedef struct {
    Str text;    /* empty: unknown */
    char *scope; /* "A::B", owned */
} TypeRef;

void type_ref_free(TypeRef *t);

int is_class_kind(NodeKind k);
/* Innermost function, property accessor or decorator whose body holds tok. */
int64_t enclosing_body(const IR *ir, size_t tok);
/* Class a function, accessor or member belongs to (out-of-line too), or -1. */
int64_t owner_class(const IR *ir, int64_t node);
/* Class designated by `name` seen from `scope`, -1 when unknown or ambiguous. */
int64_t find_class(const IR *ir, const char *name, const char *scope);
/* Next base class of `cls`. Start with *next = 0; returns 0 at the end. *out
   is -1 for a base whose definition is not visible. */
int next_base_class(const IR *ir, int64_t cls, size_t *next, int64_t *out);

/* Token after the type written at s (`const std::vector<int>&`), or TOK_NONE
   when there is no type there. Never looks past `limit`. */
size_t type_end(const TokenVec *tv, size_t s, size_t limit);
/* Type of the expression a..b. Returns 0 when it cannot be determined. */
int expr_type(const IR *ir, size_t a, size_t b, TypeRef *out);
/* Class of the object in `object.member` / `pointer->member`. */
int64_t receiver_class_of(const IR *ir, size_t a, size_t sep);
/* Is `name` a local variable, parameter, member or global visible at tok? */
int variable_is_visible(const IR *ir, size_t tok, const char *name);

#endif /* CXXE_SEMA_TYPE_LOOKUP_H */
