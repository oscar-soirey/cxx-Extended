/*
 * Sema/MatchArms.c
 *
 * Splits the body of a match into its arms (see MatchArms.h).
 */

#include "Core/Common.h"
#include "Sema/MatchArms.h"
#include "Core/Memory.h"
#include "Core/StrBuf.h"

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
static size_t read_pattern(const IR *ir, size_t i, size_t close, int expression, MatchArm *arm) {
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

/* The end of an arm is not marked in the source: after each statement, tries
   to read a pattern. */
size_t match_arms(const IR *ir, const IRNode *node, MatchArm **out) {
    const TokenVec *tv = &ir->tokens;
    size_t open = (size_t)node->tok_b, close = (size_t)node->last_tok, i = open + 1, n = 0;
    int expression = !node->aux;
    MatchArm *arms = NULL;
    while (i < close) {
        MatchArm arm;
        size_t body = read_pattern(ir, i, close, expression, &arm), j;
        if (body == TOK_NONE) ir_die_at(ir, i, "expected a pattern (a type, 'case value' or 'default') followed by '%s' in match", expression ? "=>" : ":");
        if (n && arms[n - 1].is_default && arms[n - 1].guard_a == TOK_NONE) ir_die_at(ir, i, "'default' must be the last case of a match");
        arm.body_a = body;
        if (!expression && body < close) {
            MatchArm next;
            if (read_pattern(ir, body, close, 0, &next) != TOK_NONE)
                ir_die_at(ir, body, "an empty case does not continue in the next one: separate the patterns with ',' or write ';' to do nothing");
        }
        /* The body runs to the next arm: try after each `;` or `}`. */
        for (j = body; j < close; ++j) {
            MatchArm next;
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
            arms = (MatchArm *)xrealloc(arms, (n + 1) * sizeof(*arms));
            arms[n++] = arm;
        } else {
            size_t next = arm.pat_a, last = arm.pat_b, a, b;
            while (tok_next_item(tv, &next, last, 1, &a, &b)) {
                arm.pat_a = a;
                arm.pat_b = b;
                arm.is_copy = b < last;
                arms = (MatchArm *)xrealloc(arms, (n + 1) * sizeof(*arms));
                arms[n++] = arm;
            }
        }
        i = j + 1;
    }
    *out = arms;
    return n;
}

/* ------------------------------------------------------------------------- */
/* Forgotten cases                                                            */
/* ------------------------------------------------------------------------- */

/* `Color::Red`, `ui::Color::Red`, `Red`: returns the token of the last name. */
static size_t enumerator_token(const TokenVec *tv, size_t a, size_t b) {
    size_t i;
    if (!tok_is_ident(tv, b)) return TOK_NONE;
    for (i = a; i < b; ++i) if (!tok_is_ident(tv, i) && !tok_is(tv, i, "::")) return TOK_NONE;
    return b;
}

static int has_enumerator(const IR *ir, const IRNode *en, const char *name) {
    int64_t c;
    for (c = en->first_child; c >= 0; c = ir->nodes[c].next_sibling)
        if (ir->nodes[c].kind == N_ENUMERATOR && !strcmp(ir->nodes[c].name, name)) return 1;
    return 0;
}

/* Two names for one value (`Last = Blue`): the list of names says nothing. */
static int has_aliases(const IR *ir, const IRNode *en) {
    int64_t c;
    for (c = en->first_child; c >= 0; c = ir->nodes[c].next_sibling) {
        const char *v = ir->nodes[c].kind == N_ENUMERATOR ? ir->nodes[c].value : NULL;
        for (; v && *v; ++v) if (isalpha((unsigned char)*v) || *v == '_') {
            char word[128];
            size_t k = 0;
            while ((isalnum((unsigned char)*v) || *v == '_') && k + 1 < sizeof(word)) word[k++] = *v++;
            word[k] = 0;
            if (strcmp(word, ir->nodes[c].name) && has_enumerator(ir, en, word)) return 1;
            if (!*v) break;
        }
    }
    return 0;
}

/* The enum that has all the names of the arms, -1 when unknown or ambiguous. */
static int64_t matched_enum(const IR *ir, const size_t *names, size_t n) {
    const TokenVec *tv = &ir->tokens;
    int64_t found = -1;
    size_t i, k;
    for (i = 0; i < ir->node_count; ++i) {
        const IRNode *en = &ir->nodes[i];
        if (en->kind != N_ENUM || (en->flags & NF_FORWARD_DECL)) continue;
        for (k = 0; k < n; ++k) {
            int qualified = names[k] > 1 && tok_is(tv, names[k] - 1, "::");
            if (!has_enumerator(ir, en, tok_text(tv, names[k]))) break;
            if ((en->flags & NF_ENUM_SCOPED) && qualified && !str_eq(tok_text(tv, names[k] - 2), en->name)) break;
        }
        if (k < n) continue;
        if (found >= 0) return -1;
        found = (int64_t)i;
    }
    return found;
}

void check_exhaustive(const IR *ir, const IRNode *node, const MatchArm *arms, size_t n) {
    const TokenVec *tv = &ir->tokens;
    size_t *names = NULL, count = 0, k, i;
    int64_t en = -1, c;
    int booleans = 0, known = n > 0;
    Str missing;
    str_init(&missing);
    for (k = 0; k < n && known; ++k) {
        size_t next = arms[k].pat_a, a, b;
        if (!arms[k].is_value) { known = 0; break; }
        while (known && tok_next_item(tv, &next, arms[k].pat_b, 1, &a, &b)) {
            size_t name = enumerator_token(tv, a, b);
            if (a == b && (tok_is(tv, a, "true") || tok_is(tv, a, "false"))) { if (arms[k].guard_a == TOK_NONE) booleans |= tok_is(tv, a, "true") ? 1 : 2; else booleans |= 4; name = a; }
            if (name == TOK_NONE) known = 0;
            names = (size_t *)xrealloc(names, (count + 1) * sizeof(*names));
            names[count++] = arms[k].guard_a == TOK_NONE ? name : TOK_NONE;
        }
    }
    if (known && booleans) {
        if (!(booleans & 1)) str_put(&missing, "true");
        if (!(booleans & 2)) { if (missing.len) str_put(&missing, ", "); str_put(&missing, "false"); }
    } else if (known) {
        /* an arm with a guard may not run: it handles nothing */
        for (i = k = 0; i < count; ++i) if (names[i] != TOK_NONE) names[k++] = names[i];
        count = k;
        en = count ? matched_enum(ir, names, count) : -1;
        if (en >= 0 && !has_aliases(ir, &ir->nodes[en]))
            for (c = ir->nodes[en].first_child; c >= 0; c = ir->nodes[c].next_sibling) {
                if (ir->nodes[c].kind != N_ENUMERATOR) continue;
                for (i = 0; i < count && strcmp(tok_text(tv, names[i]), ir->nodes[c].name); ++i) {}
                if (i < count) continue;
                if (missing.len) str_put(&missing, ", ");
                str_put(&missing, ir->nodes[c].name);
            }
    }
    free(names);
    if (missing.len) ir_die_at(ir, node->first_tok, "match does not handle %s: add the missing cases, or 'default'", missing.data);
    str_free(&missing);
}

int only_type_arms(const MatchArm *arms, size_t n) {
    size_t k;
    for (k = 0; k < n; ++k) if (arms[k].is_value || arms[k].is_default || arms[k].guard_a != TOK_NONE) return 0;
    return n > 0;
}
