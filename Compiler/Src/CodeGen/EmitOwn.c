/*
 * CodeGen/EmitOwn.c
 *
 * A class with an `own` field cannot be copied, only moved.
 */

#include "Core/Common.h"
#include "CodeGen/CodeGenInternal.h"
#include "Core/Memory.h"

static int has_own_field(const IR *ir, const IRNode *cls) {
    int64_t c;
    for (c = cls->first_child; c >= 0; c = ir->nodes[c].next_sibling) {
        const IRNode *f = &ir->nodes[c];
        if (f->kind == N_FIELD_DECL && (f->flags & NF_OWN) && !(f->type && (strstr(f->type, "static") || strchr(f->type, '&')))) return 1;
    }
    return 0;
}

/* The member comes last and has a default value: the class is still an
   aggregate, initialised as before. */
void plan_own_members(Emit *e) {
    const IR *ir = e->ir;
    size_t i;
    for (i = 0; i < ir->node_count; ++i) {
        const IRNode *cls = &ir->nodes[i];
        if ((cls->kind != N_CLASS && cls->kind != N_STRUCT) || (cls->flags & (NF_EXTERNAL_DECL | NF_FORWARD_DECL)) || !has_own_field(ir, cls)) continue;
        e->needs_runtime = 1;
        add_insertion(e, tok_match(&ir->tokens, (size_t)cls->tok_b), xstrdup0(" public: CXXE_NO_UNIQUE_ADDRESS stde::detail::MoveOnly cxxe_move_only{}; "));
    }
}
