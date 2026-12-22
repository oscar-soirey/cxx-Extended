/*
 * Sema/Resolve.h
 *
 * Semantic passes run between parsing and code generation:
 *   Decorators.c  meaning and validity of every decorator
 *   NamedArgs.c   binding of name=value arguments to parameters
 *   Properties.c  property reads and writes (see Properties.h)
 */

#ifndef CXXE_SEMA_RESOLVE_H
#define CXXE_SEMA_RESOLVE_H

#include "Core/Common.h"
#include "Core/StrBuf.h"
#include "Ir/Ir.h"

/* ---- Decorators ---- */

/* Sets NF_REGISTERED, NF_EXPOSED... on decorated declarations, resolves
   custom decorators (node.tok_a = index of the N_CUSTOM_DECORATOR) and rejects
   invalid uses. */
void resolve_decorators(IR *ir);
/* Declaration of the custom decorator used by `use`, looked up from the
   innermost scope outward. -1 when there is none. */
int64_t find_custom_decorator(const IR *ir, const IRNode *use);
/* k-th child of kind `kind` (-1 when there are fewer) and how many there are. */
int64_t nth_child(const IR *ir, const IRNode *n, NodeKind kind, size_t k);
size_t count_children(const IR *ir, const IRNode *n, NodeKind kind);

/* Argument given by the use of a custom decorator to one of its parameters, by
   position or by name. Returns 0 when it is left to its default value. */
int decorator_argument(const IR *ir, const IRNode *use, const IRNode *param, size_t index, size_t *a, size_t *b);

/* ---- Named arguments ---- */

/* Argument layout chosen for a call using named arguments. slot[i] is the
   argument node bound to parameter i, or -1 when its default value is used.
   Parameters after param_count are omitted (C++ applies their defaults).
   When fn is a class node, the call initialises an aggregate and the
   "parameters" are its fields. */
typedef struct {
    int64_t fn;
    size_t param_count;
    int64_t *slot;
} NamedCallPlan;

int node_is_named_call(const IR *ir, int64_t id);
/* 1: planned; 0: leave the call as written (no visible declaration, or the
   `x = 1` is an ordinary assignment); -1: no candidate fits (why). */
int plan_named_call(const IR *ir, const IRNode *call, NamedCallPlan *plan, Str *why);
void named_call_plan_free(NamedCallPlan *plan);
/* Default value of parameter `index`, also searched on other declarations of
   the same function. NULL when there is none; caller frees. */
char *param_default_text(const IR *ir, const IRNode *fn, size_t index);
/* Reports calls that cannot be planned; records the parameter of each named
   argument (arg.aux). */
void resolve_named_args(IR *ir);
int64_t function_param_by_name(const IR *ir, const IRNode *fn, const char *name, size_t *index_out);
size_t function_param_count(const IR *ir, const IRNode *fn);

#endif /* CXXE_SEMA_RESOLVE_H */
