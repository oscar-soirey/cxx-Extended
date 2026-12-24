/*
 * CodeGen/CodeGenInternal.h
 *
 * State and helpers shared by the code generation files.
 *
 * Generation copies the source text and replaces the CXXE constructs found by
 * the previous stages. Each construct is an IR node covering a token range;
 * its emitter writes C++ and calls emit_range() for the parts that are still
 * source code, so constructs nest freely.
 *
 * Emitters keep their output on as few lines as the source: a line that moves
 * costs a #line directive.
 */

#ifndef CXXE_CODE_GEN_CODE_GEN_INTERNAL_H
#define CXXE_CODE_GEN_CODE_GEN_INTERNAL_H

#include "Core/Common.h"
#include "Core/StrBuf.h"
#include "Ir/Ir.h"
#include "Lexer/TokenNav.h"
#include "Sema/TypeLookup.h"

/* Identifier replaced while a decorator or accessor body is being copied. */
typedef struct {
    const char *name;
    const char *text;
} Substitution;

/* Text inserted right before a token (attributes, generated members). */
typedef struct {
    size_t tok;
    char *text;
} Insertion;

typedef struct Emit {
    const IR *ir;
    Str *out;
    size_t *order;         /* nodes with an emitter, by first token, outermost first */
    size_t order_n;
    Substitution *subst;
    size_t subst_n;
    const char *accessor;  /* property whose accessor is being copied, or NULL */
    int in_setter;
    const char *func_args; /* what `func(...)` forwards in a decorator body */
    Insertion *insert;     /* sorted by token */
    size_t insert_n;
    int dynamic_is_a_name; /* the file declares an enumerator called `dynamic` */
    int needs_runtime;
    int needs_tasks;       /* <task> must be included */
    int needs_gpu;         /* <gpu> too */
    Str *detached;         /* spawn f(name=value): receives the values, or NULL */
    unsigned detached_n;
    char *registry;        /* namespace of this file's register_all(), or NULL */
    size_t floor;          /* nodes before this position of `order` are being emitted */
    int no_checks;         /* leave out the checks of safe code (in decltype) */
    int one_line;          /* comments and line breaks are written as a space */
    unsigned unique;       /* counter for generated names */
} Emit;

/* ---- Emitter.c ---- */
void put(Emit *e, const char *s);
void putf(Emit *e, const char *fmt, ...);
void put_c_string(Emit *e, const char *s);
/* Source code a..b with every construct translated. The trivia in front of a
   is not written. */
void emit_range(Emit *e, size_t a, size_t b);
/* Same, into a malloc'd string. */
char *range_text(Emit *e, size_t a, size_t b);
/* Trivia in front of token i (comments, line breaks). */
void put_trivia(Emit *e, size_t i);
/* #line <line> "<path>", on a line of its own. */
void put_line(Str *out, const char *path, size_t line);
void emit_init(Emit *e, const IR *ir, Str *out);
void emit_free(Emit *e);
/* Opens a lambda: `[&]` in a function, `[]` elsewhere. */
const char *lambda_intro(const Emit *e, size_t tok);
void add_insertion(Emit *e, size_t tok, char *text);

/* ---- One emitter per construct ---- */
void emit_named_call(Emit *e, const IRNode *call);
void emit_match(Emit *e, const IRNode *node);
void emit_defer(Emit *e, const IRNode *node);
void emit_null_safe(Emit *e, const IRNode *node, int optional_result);
void emit_coalesce(Emit *e, const IRNode *node);
void emit_interpolated_string(Emit *e, const IRNode *node);
void emit_property(Emit *e, const IRNode *prop);
void emit_property_operation(Emit *e, const IRNode *node);
void emit_decorated_function(Emit *e, const IRNode *fn);
void emit_get_member(Emit *e, const IRNode *node);
void emit_factory_call(Emit *e, const IRNode *node);

void emit_spawn(Emit *e, const IRNode *node);
void emit_parallel(Emit *e, const IRNode *node);
void emit_parallel_for(Emit *e, const IRNode *node);
void emit_lock(Emit *e, const IRNode *node);
void emit_gpu_for(Emit *e, const IRNode *node);
/* The parts of the header of a loop (EmitParallel.c): the other side of the
   comparison a..b, TOK_NONE when it has another form, and the step written by
   a..b, 0 in this case. */
size_t loop_limit(const IR *ir, size_t a, size_t b, const char *name, int *inclusive);
int put_step(Emit *e, size_t a, size_t b, const char *name);
/* Reports a return, break or goto that would leave a..b, called `place`. */
void check_jumps(const IR *ir, size_t a, size_t b, const char *place);
void emit_try(Emit *e, const IRNode *node);
void emit_try_value(Emit *e, const IRNode *node);
void emit_safe_check(Emit *e, const IRNode *node);

int is_decorated_function(const IR *ir, const IRNode *n);
int is_factory_call(const IRNode *n);

/* ---- Whole-file features ---- */
/* Name of the namespace holding register_all(), NULL when nothing needs to be
   registered. Caller frees. */
char *registry_namespace(const IR *ir);
void emit_registry(Emit *e);
void plan_lifecycle_attributes(Emit *e);
/* Attributes of a property, written in front of each accessor. Caller frees. */
char *property_attributes(Emit *e, const IRNode *prop);
void plan_serializers(Emit *e);
/* Writes a second version of the @gpu functions, for the gpu for loops. */
void plan_gpu_functions(Emit *e);
void plan_own_members(Emit *e);

#endif /* CXXE_CODE_GEN_CODE_GEN_INTERNAL_H */
