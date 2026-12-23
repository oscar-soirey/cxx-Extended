/*
 * CodeGen/EmitMatch.c
 *
 * match statements and expressions.
 *
 *   match value {
 *       int:                 statements      type pattern; value is an int here
 *       float, double:       statements      several types, one copy of the arm for each
 *       std::string if (c):  statements      type pattern with a guard
 *       case 1, 2:           statements      value pattern
 *       case 3 ... 9:         statements      inclusive range
 *       default:             statements      also spelled `_`
 *   }
 *
 *   auto text = match value { int => "integer"; default => "other"; };
 *
 * A statement becomes an if / else-if chain, so break, continue and return
 * keep their usual meaning inside an arm. An expression becomes a lambda.
 */

#include "Core/Common.h"
#include "CodeGen/CodeGenInternal.h"
#include "Core/Memory.h"
#include "Sema/MatchArms.h"

/* `auto&& name = <value as the pattern type>;` for type patterns. */
static void emit_binding(Emit *e, const MatchArm *arm, const char *name, unsigned id, int simple) {
    if (!*name) return;
    if (!arm->is_value && !arm->is_default) {
        putf(e, "[[maybe_unused]] auto&& %s = stde::detail::match_as<", name);
        emit_range(e, arm->pat_a, arm->pat_b);
        putf(e, ">(cxxe_m%u); ", id);
    } else if (!simple) putf(e, "[[maybe_unused]] auto&& %s = cxxe_m%u; ", name, id);
}

/* Condition of one arm on the temporary cxxe_m<id>. */
static void emit_condition(Emit *e, const MatchArm *arm, const char *name, unsigned id, int simple) {
    const TokenVec *tv = &e->ir->tokens;
    if (arm->is_value) {
        size_t next = arm->pat_a, a, b, count = 0;
        put(e, "(");
        while (tok_next_item(tv, &next, arm->pat_b, 1, &a, &b)) {
            size_t dots = a;
            if (count++) put(e, " || ");
            while (dots <= b && !tok_is(tv, dots, "...")) dots++;
            if (dots < b && dots > a) {
                putf(e, "stde::detail::match_range(cxxe_m%u, ", id);
                emit_range(e, a, dots - 1);
                put(e, ", ");
                emit_range(e, dots + 1, b);
            } else {
                putf(e, "stde::detail::match_value(cxxe_m%u, ", id);
                emit_range(e, a, b);
            }
            put(e, ")");
        }
        put(e, ")");
    } else if (!arm->is_default) {
        putf(e, "stde::detail::match_is<");
        emit_range(e, arm->pat_a, arm->pat_b);
        putf(e, ">(cxxe_m%u)", id);
    } else put(e, "true");
    if (arm->guard_a != TOK_NONE) {
        put(e, " && [&]() -> bool { ");
        emit_binding(e, arm, name, id, simple);
        put(e, "return static_cast<bool>(");
        emit_range(e, arm->guard_a, arm->guard_b);
        put(e, "); }()");
    }
}

static int always_matches(const MatchArm *arm) { return arm->is_default && arm->guard_a == TOK_NONE; }

/* A copy is written on one line, so that the lines of the output still match
   those of the source. */
static int begin_arm(Emit *e, const MatchArm *arm) {
    int saved = e->one_line;
    size_t i;
    if (arm->is_copy) e->one_line = 1;
    for (i = arm->body_a; i <= arm->body_b; ++i) if (e->ir->tokens.v[i].kind == TK_PP) e->one_line = saved; /* a directive needs its line */
    return saved;
}

static void put_arm_trivia(Emit *e, const MatchArm *arm) {
    put_trivia(e, tok_is(&e->ir->tokens, arm->pat_a - 1, "case") ? arm->pat_a - 1 : arm->pat_a);
}

/* if (...) { arm } else if (...) { arm } ... on the temporary cxxe_m<id>. */
static void emit_statement(Emit *e, const MatchArm *arms, size_t n, const char *name, unsigned id, int simple) {
    size_t i;
    for (i = 0; i < n; ++i) {
        const MatchArm *arm = &arms[i];
        int saved = begin_arm(e, arm);
        put_arm_trivia(e, arm);
        if (i) put(e, "else ");
        if (!always_matches(arm)) { put(e, "if ("); emit_condition(e, arm, name, id, simple); put(e, ") "); }
        put(e, "{ ");
        emit_binding(e, arm, name, id, simple);
        if (arm->body_a <= arm->body_b) {
            put_trivia(e, arm->body_a);
            emit_range(e, arm->body_a, arm->body_b);
        }
        put(e, " }");
        e->one_line = saved;
    }
}

/* Each value becomes a lambda, so that the type of the whole expression can be
   the common type of all the values before any of them is computed. */
static void emit_expression(Emit *e, const MatchArm *arms, size_t n, const char *name, unsigned id, int simple) {
    size_t i;
    for (i = 0; i < n; ++i) {
        const MatchArm *arm = &arms[i];
        int saved = begin_arm(e, arm);
        put_arm_trivia(e, arm);
        putf(e, "auto cxxe_v%u_%zu = [&]() -> decltype(auto) { ", id, i);
        emit_binding(e, arm, name, id, simple);
        put(e, tok_is(&e->ir->tokens, arm->body_a, "throw") ? "" : "return ");
        emit_range(e, arm->body_a, arm->body_b);
        put(e, "; };");
        e->one_line = saved;
    }
    putf(e, " using cxxe_r%u = stde::detail::CommonResult<", id);
    for (i = 0; i < n; ++i) putf(e, "%sdecltype(cxxe_v%u_%zu())", i ? ", " : "", id, i);
    put(e, ">;");
    for (i = 0; i < n; ++i) {
        if (!always_matches(&arms[i])) { put(e, " if ("); emit_condition(e, &arms[i], name, id, simple); put(e, ")"); }
        putf(e, " return stde::detail::match_result<cxxe_r%u>(cxxe_v%u_%zu);", id, id, i);
    }
    if (!always_matches(&arms[n - 1])) put(e, " stde::detail::match_failed();");
}

/* Is token i in code marked `safe`? */
static int is_safe_code(const IR *ir, size_t i) {
    size_t k;
    int safe = 0;
    for (k = 0; k < ir->node_count; ++k) { /* an inner word comes after the outer one */
        const IRNode *s = &ir->nodes[k];
        if (s->kind == N_SAFE && !(s->flags & NF_EXTERNAL_DECL) && s->tok_a <= i && i <= s->tok_b) safe = (int)s->aux;
    }
    return safe;
}

/* The subject is evaluated once, into cxxe_m<id>. Each arm then declares the
   name of the subject again, as a reference with the type of the pattern. */
void emit_match(Emit *e, const IRNode *node) {
    MatchArm *arms;
    size_t n = match_arms(e->ir, node, &arms), subject = (size_t)node->first_tok + 1;
    unsigned id = ++e->unique;
    const char *name = node->name ? node->name : "";
    int simple = (size_t)node->tok_a == subject; /* the bound name is the subject itself */
    int strict = !node->aux || is_safe_code(e->ir, (size_t)node->first_tok); /* every case must be handled */
    e->needs_runtime = 1;
    if (strict && n && !always_matches(&arms[n - 1])) check_exhaustive(e->ir, node, arms, n);
    if (!node->aux) putf(e, "%s() ", lambda_intro(e, (size_t)node->first_tok));
    putf(e, "{ [[maybe_unused]] auto&& cxxe_m%u = ", id);
    emit_range(e, subject, (size_t)node->tok_a);
    put(e, ";");
    if (strict && only_type_arms(arms, n)) { /* only C++ knows the types of a std::variant */
        size_t k;
        putf(e, " stde::detail::check_alternatives<stde::detail::remove_cvref_t<decltype(cxxe_m%u)>", id);
        for (k = 0; k < n; ++k) { put(e, ", "); emit_range(e, arms[k].pat_a, arms[k].pat_b); }
        put(e, ">();");
    }
    if (node->aux) emit_statement(e, arms, n, name, id, simple); else emit_expression(e, arms, n, name, id, simple);
    put_trivia(e, (size_t)node->last_tok);
    put(e, node->aux ? "}" : "}()");
    free(arms);
}
