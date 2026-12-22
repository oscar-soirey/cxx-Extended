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

typedef struct {
    size_t pat_a, pat_b;     /* pattern, without `case` and without guard */
    size_t guard_a, guard_b; /* guard condition, TOK_NONE when absent */
    size_t body_a, body_b;   /* empty when body_a > body_b */
    int is_value, is_default;
    int is_copy;             /* same source as the next arm, for another type */
} Arm;

/* Could a..b be a type? (names, templates, pointers, references) */
static int looks_like_type(const TokenVec *tv, size_t a, size_t b) {
    static const char *const allowed[] = { "::", "*", "&", "&&", "const", "volatile", "unsigned", "signed", "int", "long", "short",
        "char", "bool", "float", "double", "void", "wchar_t", "char8_t", "char16_t", "char32_t", "struct", "class", "enum", "typename", NULL };
    size_t i;
    if (a > b) return 0;
    for (i = a; i <= b; ++i) {
        if (tok_is(tv, i, "<")) { size_t m = tok_template_close(tv, i, b); if (m == TOK_NONE) return 0; i = m; continue; }
        if (tok_is(tv, i, "[") || tok_is(tv, i, "(")) { size_t m = tok_match(tv, i); if (i == a || m == TOK_NONE || m > b) return 0; i = m; continue; }
        if (!tok_is_ident(tv, i) && !tok_is_any(tv, i, allowed)) return 0;
    }
    return 1;
}

/* One or several types separated by commas. */
static int looks_like_types(const TokenVec *tv, size_t a, size_t b) {
    size_t next = a, s, e, end = a;
    while (tok_next_item(tv, &next, b, 1, &s, &e)) {
        if (!looks_like_type(tv, s, e)) return 0;
        end = e + 1;
    }
    return end == b + 1;
}

/* Reads the pattern starting at i. Returns the token after its `:` or `=>`,
   or TOK_NONE when i does not start an arm. */
static size_t read_pattern(const IR *ir, size_t i, size_t close, int expression, Arm *arm) {
    const TokenVec *tv = &ir->tokens;
    const char *arrow = expression ? "=>" : ":";
    size_t j, first = i, end = TOK_NONE;
    memset(arm, 0, sizeof(*arm));
    arm->guard_a = arm->guard_b = TOK_NONE;
    if (tok_is(tv, i, "case")) { arm->is_value = 1; first++; }
    for (j = first; j < close; ++j) {
        if (tok_is(tv, j, arrow) || tok_is(tv, j, "=>")) { end = j; break; }
        if (expression && tok_is(tv, j, ":")) ir_die_at(ir, j, "the cases of a match expression are written 'pattern => value'");
        if (tok_is(tv, j, "?") || tok_is(tv, j, ";") || tok_is(tv, j, "{") || tok_is(tv, j, "}") || tok_is_assign_op(tv, j)) return TOK_NONE;
        if (tok_is(tv, j, "(") || tok_is(tv, j, "[")) { j = tok_match(tv, j); if (j == TOK_NONE) return TOK_NONE; }
        else if (tok_is(tv, j, "<")) { size_t m = tok_template_close(tv, j, close); if (m != TOK_NONE) j = m; }
        else if (tok_is(tv, j, "if") && tok_is(tv, j + 1, "(")) {
            arm->guard_a = j + 2;
            arm->guard_b = tok_match(tv, j + 1);
            if (arm->guard_b == TOK_NONE) return TOK_NONE;
            j = arm->guard_b--;
        }
    }
    if (end == TOK_NONE || end == first) return TOK_NONE;
    arm->pat_a = first;
    arm->pat_b = arm->guard_a != TOK_NONE ? arm->guard_a - 3 : end - 1;
    if (arm->pat_a > arm->pat_b || arm->pat_b >= tv->n) return TOK_NONE;
    if (!arm->is_value) {
        uint32_t k = tv->v[first].kind;
        arm->is_default = arm->pat_a == arm->pat_b && (tok_is(tv, first, "default") || tok_is(tv, first, "_"));
        /* literals need no `case` */
        if (k == TK_NUMBER || k == TK_STRING || k == TK_CHAR || tok_is(tv, first, "true") || tok_is(tv, first, "false") ||
            tok_is(tv, first, "-") || tok_is(tv, first, "nullptr")) arm->is_value = 1;
        else if (!arm->is_default && !looks_like_types(tv, arm->pat_a, arm->pat_b)) return TOK_NONE;
    }
    return end + 1;
}

/* Splits the body of a match into arms. */
static size_t collect_arms(const IR *ir, const IRNode *node, Arm **out) {
    const TokenVec *tv = &ir->tokens;
    size_t open = (size_t)node->tok_b, close = (size_t)node->last_tok, i = open + 1, n = 0;
    int expression = !node->aux;
    Arm *arms = NULL;
    while (i < close) {
        Arm arm;
        size_t body = read_pattern(ir, i, close, expression, &arm), j;
        if (body == TOK_NONE) ir_die_at(ir, i, "expected a pattern (a type, 'case value' or 'default') followed by '%s' in match", expression ? "=>" : ":");
        if (n && arms[n - 1].is_default && arms[n - 1].guard_a == TOK_NONE) ir_die_at(ir, i, "'default' must be the last case of a match");
        arm.body_a = body;
        /* The body runs to the next arm: try after each `;` or `}`. */
        for (j = body; j < close; ++j) {
            Arm next;
            if (tok_is(tv, j, "(") || tok_is(tv, j, "[") || tok_is(tv, j, "{")) {
                int block = tok_is(tv, j, "{");
                j = tok_match(tv, j);
                if (j == TOK_NONE) ir_die_at(ir, node->first_tok, "unbalanced brackets in match");
                if (!block || expression) continue;
            } else if (!tok_is(tv, j, ";") && !(expression && tok_is(tv, j, ","))) continue;
            if (j + 1 >= close || tok_is(tv, j + 1, "else") || read_pattern(ir, j + 1, close, expression, &next) != TOK_NONE) break;
            if (expression) ir_die_at(ir, j + 1, "expected a pattern followed by '=>' in match");
        }
        if (j >= close) j = close - 1;
        arm.body_b = j;
        if (expression) {
            if (tok_is(tv, arm.body_b, ";") || tok_is(tv, arm.body_b, ",")) arm.body_b--;
            if (arm.body_a > arm.body_b) ir_die_at(ir, body - 1, "missing value after '=>' in match");
        }
        if (arm.is_value || arm.is_default) {
            arms = (Arm *)xrealloc(arms, (n + 1) * sizeof(*arms));
            arms[n++] = arm;
        } else {
            size_t next = arm.pat_a, last = arm.pat_b, a, b;
            while (tok_next_item(tv, &next, last, 1, &a, &b)) {
                arm.pat_a = a;
                arm.pat_b = b;
                arm.is_copy = b < last;
                arms = (Arm *)xrealloc(arms, (n + 1) * sizeof(*arms));
                arms[n++] = arm;
            }
        }
        i = j + 1;
    }
    *out = arms;
    return n;
}

/* `auto&& name = <value as the pattern type>;` for type patterns. */
static void emit_binding(Emit *e, const Arm *arm, const char *name, unsigned id, int simple) {
    if (!*name) return;
    if (!arm->is_value && !arm->is_default) {
        putf(e, "[[maybe_unused]] auto&& %s = stde::detail::match_as<", name);
        emit_range(e, arm->pat_a, arm->pat_b);
        putf(e, ">(cxxe_m%u); ", id);
    } else if (!simple) putf(e, "[[maybe_unused]] auto&& %s = cxxe_m%u; ", name, id);
}

/* Condition of one arm on the temporary cxxe_m<id>. */
static void emit_condition(Emit *e, const Arm *arm, const char *name, unsigned id, int simple) {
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

static int always_matches(const Arm *arm) { return arm->is_default && arm->guard_a == TOK_NONE; }

/* A copy is written on one line, so that the lines of the output still match
   those of the source. */
static int begin_arm(Emit *e, const Arm *arm) {
    int saved = e->one_line;
    size_t i;
    if (arm->is_copy) e->one_line = 1;
    for (i = arm->body_a; i <= arm->body_b; ++i) if (e->ir->tokens.v[i].kind == TK_PP) e->one_line = saved; /* a directive needs its line */
    return saved;
}

static void put_arm_trivia(Emit *e, const Arm *arm) {
    put_trivia(e, tok_is(&e->ir->tokens, arm->pat_a - 1, "case") ? arm->pat_a - 1 : arm->pat_a);
}

static void emit_statement(Emit *e, const Arm *arms, size_t n, const char *name, unsigned id, int simple) {
    size_t i;
    for (i = 0; i < n; ++i) {
        const Arm *arm = &arms[i];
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
static void emit_expression(Emit *e, const Arm *arms, size_t n, const char *name, unsigned id, int simple) {
    size_t i;
    for (i = 0; i < n; ++i) {
        const Arm *arm = &arms[i];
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

void emit_match(Emit *e, const IRNode *node) {
    Arm *arms;
    size_t n = collect_arms(e->ir, node, &arms), subject = (size_t)node->first_tok + 1;
    unsigned id = ++e->unique;
    const char *name = node->name ? node->name : "";
    int simple = (size_t)node->tok_a == subject; /* the bound name is the subject itself */
    e->needs_runtime = 1;
    if (!node->aux) putf(e, "%s() ", lambda_intro(e, (size_t)node->first_tok));
    putf(e, "{ [[maybe_unused]] auto&& cxxe_m%u = ", id);
    emit_range(e, subject, (size_t)node->tok_a);
    put(e, ";");
    if (node->aux) emit_statement(e, arms, n, name, id, simple); else emit_expression(e, arms, n, name, id, simple);
    put_trivia(e, (size_t)node->last_tok);
    put(e, node->aux ? "}" : "}()");
    free(arms);
}
