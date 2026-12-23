/*
 * CodeGen/EmitSafe.c
 *
 * Checks added to the expressions of safe code (see Sema/Safety.c). Each one
 * is a call to the runtime with the expression as argument; the helpers either
 * check at run time or refuse the type with a static_assert.
 */

#include "Core/Common.h"
#include "CodeGen/CodeGenInternal.h"

static void put_location(Emit *e) { put(e, ", __FILE__, __LINE__)"); }

/* Wraps the expression in the helper that verifies it. The location given to
   the helpers is that of the .cppe file, thanks to #line. */
void emit_safe_check(Emit *e, const IRNode *node) {
    size_t a = (size_t)node->first_tok, b = (size_t)node->last_tok;
    int saved = e->no_checks;
    e->needs_runtime = 1;
    switch ((SafeCheck)node->aux) {
    case SC_OWN_TYPE:
        put(e, "stde::detail::not_copied<");
        emit_range(e, (size_t)node->tok_a, (size_t)node->tok_b);
        put(e, ">(");
        emit_range(e, a, b);
        put(e, ")");
        break;
    case SC_OWN_POINTER:
        put(e, "stde::detail::not_copied<");
        emit_range(e, (size_t)node->tok_a, (size_t)node->tok_b);
        put(e, "*>(");
        emit_range(e, a, b);
        put(e, ")");
        break;
    case SC_OWN_MEMBER:
        put(e, "stde::detail::not_copied<decltype(");
        emit_range(e, (size_t)node->tok_a, (size_t)node->tok_b);
        put(e, ")>(");
        emit_range(e, a, b);
        put(e, ")");
        break;
    case SC_OWN_ASSIGNED:
        put(e, "stde::detail::not_copied<std::remove_reference_t<decltype(");
        e->no_checks = 1;
        emit_range(e, (size_t)node->tok_a, (size_t)node->tok_b);
        e->no_checks = saved;
        put(e, ")>>(");
        emit_range(e, a, b);
        put(e, ")");
        break;
    case SC_INIT:
        emit_range(e, a, b);
        put(e, "{}");
        break;
    case SC_VIEW:
        put(e, "stde::detail::not_temporary(");
        emit_range(e, a, b);
        put(e, ")");
        break;
    case SC_SUM:
        put(e, "stde::detail::safe_operand<decltype(");
        e->no_checks = 1;
        emit_range(e, (size_t)node->tok_a, (size_t)node->tok_b);
        e->no_checks = saved;
        put(e, ")>(");
        emit_range(e, a, b);
        put(e, ")");
        break;
    case SC_NO_POINTER:
        put(e, "stde::detail::not_pointer(");
        emit_range(e, a, b);
        put(e, ")");
        break;
    case SC_NON_EMPTY:
        put(e, "stde::detail::not_empty(");
        emit_range(e, a, b);
        put_location(e);
        break;
    case SC_DEREF:
        put(e, "stde::detail::not_null(");
        emit_range(e, a, b);
        put_location(e);
        break;
    case SC_INDEX:
        put(e, "stde::detail::at(");
        emit_range(e, a, (size_t)node->tok_a - 1);
        put(e, ", ");
        emit_range(e, (size_t)node->tok_a + 1, b - 1);
        put_location(e);
        break;
    }
}
