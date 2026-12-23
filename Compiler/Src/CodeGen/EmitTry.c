/*
 * CodeGen/EmitTry.c
 *
 * auto x = try f();   becomes
 *
 *   auto&& cxxe_try12 = f();
 *   if (!stde::detail::succeeded(cxxe_try12)) return stde::detail::propagate(...);
 *   auto x = stde::detail::take(...);
 */

#include "Core/Common.h"
#include "CodeGen/CodeGenInternal.h"
#include "Core/Memory.h"

static void put_result(Emit *e, const char *function, size_t id) {
    putf(e, "stde::detail::%s(static_cast<decltype(cxxe_try%zu)&&>(cxxe_try%zu))", function, id, id);
}

/* Does the statement declare a variable? It must then stay in the scope of
   the statement. */
static int is_declaration(const Emit *e, const IRNode *node) {
    size_t a = (size_t)node->first_tok, end = type_end(&e->ir->tokens, a, (size_t)node->tok_a);
    return end != TOK_NONE && (tok_is_ident(&e->ir->tokens, end) || (tok_is(&e->ir->tokens, end, "[") && tok_is(&e->ir->tokens, a, "auto")));
}

void emit_try(Emit *e, const IRNode *node) {
    size_t word = (size_t)node->tok_a, last = (size_t)node->last_tok;
    int alone = node->first_tok == word, braces = !alone && !is_declaration(e, node);
    e->needs_runtime = 1;
    if (alone || braces) put(e, "{ ");
    else if (word > 0 && node->first_tok > 0 && (tok_is(&e->ir->tokens, (size_t)node->first_tok - 1, ")") || tok_is(&e->ir->tokens, (size_t)node->first_tok - 1, "else")))
        ir_die_at(e->ir, node->first_tok, "a variable declared here cannot be used: write a block");
    putf(e, "auto&& cxxe_try%zu = ", word);
    emit_range(e, word + 1, (size_t)node->tok_b);
    putf(e, "; if (!stde::detail::succeeded(cxxe_try%zu)) return ", word);
    put_result(e, "propagate", word);
    put(e, "; ");
    if (!alone) emit_range(e, (size_t)node->first_tok, last);
    if (alone || braces) put(e, " }");
}

void emit_try_value(Emit *e, const IRNode *node) { put_result(e, "take", (size_t)node->first_tok); }
