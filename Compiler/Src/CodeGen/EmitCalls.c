/*
 * CodeGen/EmitCalls.c
 *
 * Calls with named arguments: f(b=1, a=2) -> f(2, 1).
 */

#include "Core/Common.h"
#include "CodeGen/CodeGenInternal.h"
#include "Core/Memory.h"
#include "Sema/Resolve.h"
#include "Sema/TypeLookup.h"

/* Value of one argument, where the call is written or, for a task, next to
   it. */
static void emit_argument(Emit *e, const IRNode *arg) {
    /* name = value: the value starts after the two first tokens */
    size_t first = (size_t)arg->first_tok + (arg->kind == N_NAMED_ARG ? 2 : 0), last = (size_t)arg->last_tok;
    if (e->detached) { /* the value is computed outside of the call */
        Str *values = e->detached;
        char *text;
        e->detached = NULL; /* calls inside the value are ordinary */
        text = range_text(e, first, last);
        e->detached = values;
        str_put(values, ", ");
        str_put(values, text);
        free(text);
        putf(e, "std::forward<decltype(cxxe_a%u)>(cxxe_a%u)", e->detached_n, e->detached_n);
        e->detached_n++;
        return;
    }
    emit_range(e, first, last);
}

/* The call as written, translating only what is inside its arguments. */
static void emit_call_unchanged(Emit *e, const IRNode *call) {
    size_t open = (size_t)call->tok_a, close = (size_t)call->tok_b;
    emit_range(e, (size_t)call->first_tok, open);
    if (close > open + 1) { put_trivia(e, open + 1); emit_range(e, open + 1, close - 1); }
    put_trivia(e, close);
    emit_range(e, close, close);
}

/* Writes the arguments in the order of the parameters. A parameter that was
   left out before a given one receives its default value explicitly, since
   C++ only allows leaving out the last ones. */
void emit_named_call(Emit *e, const IRNode *call) {
    const IR *ir = e->ir;
    NamedCallPlan plan;
    Str why;
    size_t open = (size_t)call->tok_a, i;
    int r, braces, aggregate;
    str_init(&why);
    r = plan_named_call(ir, call, &plan, &why);
    if (r < 0) ir_die_at(ir, call->first_tok, "%s", why.data ? why.data : "invalid named arguments");
    str_free(&why);
    if (r == 0) {
        named_call_plan_free(&plan);
        emit_call_unchanged(e, call);
        return;
    }
    /* An aggregate can only be initialised with braces before C++20. */
    aggregate = is_class_kind(ir->nodes[plan.fn].kind);
    braces = aggregate || tok_is(&ir->tokens, open, "{");
    emit_range(e, (size_t)call->first_tok, open - 1);
    put(e, braces ? "{" : "(");
    for (i = 0; i < plan.param_count; ++i) {
        if (i) put(e, ", ");
        if (plan.slot[i] >= 0) emit_argument(e, &ir->nodes[plan.slot[i]]);
        else {
            char *d = param_default_text(ir, &ir->nodes[plan.fn], i);
            put(e, d ? d : "{}");
            free(d);
        }
    }
    put(e, braces ? "}" : ")");
    named_call_plan_free(&plan);
}
