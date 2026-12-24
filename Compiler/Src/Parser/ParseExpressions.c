/*
 * Parser/ParseExpressions.c
 *
 * Recognition of CXXE constructs inside code (function bodies, initialisers,
 * default arguments): calls with named arguments, get_member, match, defer,
 * null safety, interpolated strings, local classes.
 *
 * Everything else stays untouched: the tokens are emitted verbatim. Property
 * accesses are found later, by Sema/Properties, because they need types.
 */

#include "Core/Common.h"
#include "Parser/ParserInternal.h"
#include "Core/Memory.h"
#include "Ir/Ir.h"
#include "Lexer/Token.h"

/* `match`, `defer`... are ordinary identifiers unless they start a statement
   (or, for match, an operand). */
static int at_statement_start(const TokenVec *tv, size_t i) {
    static const char *const before[] = { ";", "{", "}", "else", "do", ")", NULL };
    if (i == 0 || tok_is_any(tv, i - 1, before) || tv->v[i - 1].kind == TK_PP) return 1;
    if (tok_is(tv, i - 1, ":")) { /* after a label or a case, not in `a ? b : c` */
        size_t j = i - 1;
        while (j > 0 && !tok_is(tv, j, ";") && !tok_is(tv, j, "{") && !tok_is(tv, j, "}")) if (tok_is(tv, j--, "?")) return 0;
        return 1;
    }
    return 0;
}

static int at_operand_start(const TokenVec *tv, size_t i) {
    static const char *const before[] = { "=", "return", "(", ",", "<<", "+", "co_return", "co_yield", "[", "?", ":", "=>", NULL };
    return at_statement_start(tv, i) || tok_is_any(tv, i - 1, before);
}

/* ------------------------------------------------------------------------- */
/* Calls                                                                      */
/* ------------------------------------------------------------------------- */

/* `name = value` is a N_NAMED_ARG, whether or not the function has such a
   parameter: Sema/NamedArgs.c decides. */
static void parse_call_arguments(Parser *p, int64_t call, size_t a, size_t b) {
    const TokenVec *tv = &p->ir->tokens;
    size_t next = a, s, e;
    while (tok_next_item(tv, &next, b, 1, &s, &e)) {
        int named = tok_is_ident(tv, s) && tok_is(tv, s + 1, "=") && s + 2 <= e;
        int64_t an = ir_add_node(p->ir, named ? N_NAMED_ARG : N_CALL_ARG, s, e, call);
        p->ir->nodes[an].aux = UINT64_MAX;
        if (named) {
            node_set_name(p->ir, an, pt(p, s));
            node_set_qualified(p->ir, an, pt(p, s));
            node_set_value_range(p, an, s + 2, e);
        }
        ir_add_child(p->ir, call, an);
        add_expr_nodes(p, an, named ? s + 2 : s, e);
    }
}

/* name(...), ns::f<T>(...), Type{name=value}. i is the first token of the
   (qualified) name. Returns the closing bracket, or TOK_NONE. */
static size_t parse_call(Parser *p, int64_t parent, size_t i, size_t b) {
    const TokenVec *tv = &p->ir->tokens;
    size_t last = i, open, close;
    int64_t n;
    char *qname, *resolved;
    for (;;) {
        size_t lt = tok_is(tv, last + 1, "<") ? tok_template_close(tv, last + 1, b) : TOK_NONE;
        if (lt != TOK_NONE && tok_is(tv, lt + 1, "::") && tok_is_word(tv, lt + 2)) { last = lt + 2; continue; }
        if (tok_is(tv, last + 1, "::") && tok_is_word(tv, last + 2) && last + 2 <= b) { last += 2; continue; }
        open = lt != TOK_NONE ? lt + 1 : last + 1;
        break;
    }
    if (open > b || (!tok_is(tv, open, "(") && !tok_is(tv, open, "{"))) return TOK_NONE;
    close = tok_match(tv, open);
    if (close == TOK_NONE || close > b) return TOK_NONE;
    if (tok_is(tv, open, "{")) {
        /* Braces only matter when they hold named arguments. */
        size_t next = open + 1, s, e;
        int named = 0;
        if (close == open + 1) return TOK_NONE;
        while (tok_next_item(tv, &next, close - 1, 1, &s, &e)) if (tok_is_ident(tv, s) && tok_is(tv, s + 1, "=")) named = 1;
        if (!named || (i > 0 && (tok_is(tv, i - 1, "enum") || tok_is(tv, i - 1, "class") || tok_is(tv, i - 1, "struct")))) return TOK_NONE;
        /* `if (x) name{...}` is fine but a block such as `else {` is not a call. */
        for (next = open + 1; next < close; ++next) if (tok_is(tv, next, ";")) return TOK_NONE;
    }
    n = ir_add_node(p->ir, N_FUNC_CALL, i, close, parent);
    qname = join_qualified(p, i, last);
    resolved = scope_qualified(p, qname);
    node_set_name(p->ir, n, pt(p, last));
    node_set_qualified(p->ir, n, qname);
    node_set_resolved(p->ir, n, resolved);
    p->ir->nodes[n].tok_a = open;
    p->ir->nodes[n].tok_b = close;
    ir_add_child(p->ir, parent, n);
    if (str_eq(qname, "stde::factory_find") && i > 0 && tok_is(tv, i - 1, "new") && tok_is(tv, close + 1, "(") && tok_is(tv, close + 2, ")")) {
        /* new stde::factory_find(name)() */
        p->ir->nodes[n].first_tok = i - 1;
        p->ir->nodes[n].last_tok = close + 2;
    }
    free(qname);
    free(resolved);
    if (close > open + 1) parse_call_arguments(p, n, open + 1, close - 1);
    return close;
}

/* receiver.get_member(name): i is `get_member`. */
static void parse_get_member(Parser *p, int64_t parent, size_t i, size_t a, size_t b) {
    const TokenVec *tv = &p->ir->tokens;
    size_t close = tok_match(tv, i + 1);
    int64_t n;
    if (close == TOK_NONE || close > b || close == i + 2 || i < a + 1) return;
    n = ir_add_node(p->ir, N_GET_MEMBER, tok_is(tv, i - 1, "?->") ? i : tok_postfix_start(tv, i - 2, a), close, parent);
    node_set_name(p->ir, n, "get_member");
    p->ir->nodes[n].tok_a = i - 1;
    p->ir->nodes[n].tok_b = i + 1;
    ir_add_child(p->ir, parent, n);
}

/* ------------------------------------------------------------------------- */
/* Statements                                                                 */
/* ------------------------------------------------------------------------- */

/* match subject [as name] { arms }. The arms are split by the emitter; their
   code is scanned by the caller like any other code. */
static int parse_match(Parser *p, int64_t parent, size_t i, size_t b) {
    static const char *const not_subject[] = { "=", ".", "->", "::", ";", ")", ",", "[", "{", "?", ":", "}", "+=", "-=", "==", "!=", "++", "--", NULL };
    const TokenVec *tv = &p->ir->tokens;
    size_t j, brace = TOK_NONE, close, subject_last;
    int arms = 0;
    int64_t n;
    if (tok_is_any(tv, i + 1, not_subject)) return 0;
    for (j = i + 1; j <= b; ++j) {
        if (tok_is(tv, j, "{")) { brace = j; break; }
        if (tok_is(tv, j, "(") || tok_is(tv, j, "[")) { j = find_matching(p, j, b + 1); continue; }
        if (tok_is(tv, j, "<")) { size_t m = tok_template_close(tv, j, b); if (m != TOK_NONE) j = m; continue; }
        if (tok_is(tv, j, ";") || tok_is(tv, j, "}") || tok_is(tv, j, ")") || tok_is(tv, j, "=")) return 0;
    }
    if (brace == TOK_NONE) return 0;
    close = tok_match(tv, brace);
    if (close == TOK_NONE || close > b) ir_die_at(p->ir, i, "unterminated match statement");
    /* `match x{1};` declares a variable of a type named match: a real match
       has at least one `pattern:` or `pattern =>`. */
    for (j = brace + 1; j < close; ++j) {
        if (tok_is(tv, j, ":") || tok_is(tv, j, "=>")) { arms = 1; break; }
        if (tok_is(tv, j, "?") || tok_is(tv, j, ";")) break;
        if (tok_is(tv, j, "(") || tok_is(tv, j, "[") || tok_is(tv, j, "{")) j = find_matching(p, j, close);
    }
    if (!arms) {
        if (tok_is(tv, close + 1, ";") || (i > 0 && !at_statement_start(tv, i))) return 0;
        ir_die_at(p->ir, i, "match must contain at least one case");
    }
    subject_last = brace - 1;
    n = ir_add_node(p->ir, N_MATCH_STMT, i, close, parent);
    if (subject_last >= i + 3 && tok_is(tv, subject_last - 1, "as") && tok_is_ident(tv, subject_last)) {
        node_set_name(p->ir, n, pt(p, subject_last));
        subject_last -= 2;
    } else if (subject_last == i + 1 && tok_is_ident(tv, subject_last)) node_set_name(p->ir, n, pt(p, subject_last));
    p->ir->nodes[n].tok_a = subject_last;
    p->ir->nodes[n].tok_b = brace;
    p->ir->nodes[n].aux = at_statement_start(tv, i); /* 1: statement, 0: expression */
    ir_add_child(p->ir, parent, n);
    return 1;
}

/* defer { ... }   or   defer statement; */
static int parse_defer(Parser *p, int64_t parent, size_t i, size_t b) {
    static const char *const starts[] = { "delete", "*", "::", "++", "--", "this", "co_await", NULL };
    const TokenVec *tv = &p->ir->tokens;
    size_t first, last, end, j;
    int64_t n;
    if (tok_is(tv, i + 1, "{")) {
        first = i + 1;
        last = end = tok_match(tv, i + 1);
        if (last == TOK_NONE || last > b) ir_die_at(p->ir, i, "unterminated defer block");
    } else {
        if (!tok_is_ident(tv, i + 1) && !tok_is_any(tv, i + 1, starts)) return 0;
        first = i + 1;
        end = find_stmt_end(p, first, b + 1);
        if (!tok_is(tv, end, ";") || end == first) return 0;
        last = end - 1;
        /* `defer x;` declares a variable: a deferred statement does something. */
        for (j = first; j <= last; ++j)
            if (tok_is(tv, j, "(") || tok_is_assign_op(tv, j) || tok_is(tv, j, "++") || tok_is(tv, j, "--") || tok_is(tv, j, "delete") || tok_is(tv, j, "<<")) break;
        if (j > last) return 0;
    }
    n = ir_add_node(p->ir, N_DEFER_STMT, i, end, parent);
    p->ir->nodes[n].tok_a = first;
    p->ir->nodes[n].tok_b = last;
    ir_add_child(p->ir, parent, n);
    return 1;
}

/* auto name = [captures](params) {...}: remembered so that calls to `name`
   accept named arguments. */
static void parse_named_lambda(Parser *p, int64_t parent, size_t i, size_t b) {
    const TokenVec *tv = &p->ir->tokens;
    size_t intro = tok_match(tv, i), open, close;
    int64_t n;
    if (i < 2 || !tok_is(tv, i - 1, "=") || !tok_is_ident(tv, i - 2) || intro == TOK_NONE || intro > b) return;
    open = intro + 1;
    if (tok_is(tv, open, "<")) { open = tok_template_close(tv, open, b); if (open == TOK_NONE) return; open++; }
    if (!tok_is(tv, open, "(")) return;
    close = tok_match(tv, open);
    if (close == TOK_NONE || close > b || close == open + 1) return;
    n = ir_add_node(p->ir, N_LAMBDA, i, close, parent);
    node_set_name(p->ir, n, pt(p, i - 2));
    node_set_qualified(p->ir, n, pt(p, i - 2));
    ir_add_child(p->ir, parent, n);
    parse_parameters(p, n, open + 1, close - 1);
}

/* ------------------------------------------------------------------------- */
/* Null safety: a?->b and a ?? b                                              */
/* ------------------------------------------------------------------------- */

/* One node for the whole chain a?->b?->c, up to the value of an assignment. */
static void parse_null_safe(Parser *p, int64_t parent, size_t i, size_t a, size_t b) {
    const TokenVec *tv = &p->ir->tokens;
    size_t start, end;
    int64_t n;
    if (i <= a || i >= b) ir_die_at(p->ir, i, "'?->' needs an object on its left and a member on its right");
    start = tok_postfix_start(tv, i - 1, a);
    if (start > a && tok_is(tv, start - 1, "?->")) return; /* later link of a chain */
    end = tok_postfix_end(tv, i + 1, b);
    n = ir_add_node(p->ir, N_NULL_SAFE, start, end, parent);
    if (tok_is_assign_op(tv, end + 1) && end + 2 <= b) {
        p->ir->nodes[n].last_tok = tok_expr_end(tv, end + 2, b);
        p->ir->nodes[n].aux = 1; /* assignment: no value */
    }
    p->ir->nodes[n].tok_a = i;
    ir_add_child(p->ir, parent, n);
}

/* `??` binds looser than + - * / % and tighter than <<, comparisons and
   logical operators, so `std::cout << a ?? b` prints `a ?? b`. */
static int binds_tighter(const TokenVec *tv, size_t i) {
    static const char *const ops[] = { "+", "-", "*", "/", "%", ".*", "->*", NULL };
    return tok_is_any(tv, i, ops);
}

/* After an operand, `-` or `*` is a binary operator. */
static int is_operand_end(const TokenVec *tv, size_t i) {
    uint32_t k = i < tv->n ? tv->v[i].kind : TK_EOF;
    return tok_is_ident(tv, i) || k == TK_NUMBER || k == TK_STRING || k == TK_CHAR || k == TK_INTERP_END ||
           tok_is(tv, i, ")") || tok_is(tv, i, "]") || tok_is(tv, i, "this") || tok_is(tv, i, "true") || tok_is(tv, i, "false") ||
           tok_is(tv, i, "nullptr");
}

static int is_prefix_op(const TokenVec *tv, size_t i) {
    static const char *const ops[] = { "*", "&", "-", "+", "!", "~", "++", "--", NULL };
    return tok_is_any(tv, i, ops);
}

/* Start of the left operand of `??`: goes back over the operators that bind
   tighter. */
static size_t coalesce_left(const TokenVec *tv, size_t last, size_t first) {
    size_t s = tok_postfix_start(tv, last, first);
    for (;;) {
        if (s >= first + 2 && tok_is(tv, s - 1, "?->")) { s = tok_postfix_start(tv, s - 2, first); continue; }
        while (s > first && is_prefix_op(tv, s - 1) && !(s >= first + 2 && is_operand_end(tv, s - 2))) s--;
        if (s >= first + 2 && binds_tighter(tv, s - 1) && is_operand_end(tv, s - 2)) { s = tok_postfix_start(tv, s - 2, first); continue; }
        return s;
    }
}

/* End of its right operand, `??` included since it is right-associative. */
static size_t coalesce_right(const TokenVec *tv, size_t i, size_t b) {
    if (tok_is(tv, i, "throw")) return tok_expr_end(tv, i, b);
    for (;;) {
        size_t e;
        while (i < b && is_prefix_op(tv, i)) i++;
        e = tv->v[i].kind == TK_INTERP_BEGIN ? tok_expr_end(tv, i, b) : tok_postfix_end(tv, i, b);
        if (tok_is(tv, i, "[")) { /* lambda */
            while (e < b && (tok_is(tv, e + 1, "{") || tok_is(tv, e + 1, "("))) e = tok_match(tv, e + 1);
        } else if (tok_is(tv, e + 1, "{") && tok_is_ident(tv, e)) { /* T{...} */
            size_t m = tok_match(tv, e + 1);
            if (m != TOK_NONE && m <= b) e = m;
        }
        if (e + 2 <= b && (binds_tighter(tv, e + 1) || tok_is(tv, e + 1, "??"))) { i = e + 2; continue; }
        return e;
    }
}

/* a ?? b ?? c gives two nodes: the whole, and `b ?? c`. */
static void parse_coalesce(Parser *p, int64_t parent, size_t i, size_t a, size_t b) {
    const TokenVec *tv = &p->ir->tokens;
    size_t left;
    int64_t n;
    if (i <= a || i >= b) ir_die_at(p->ir, i, "'\?\?' needs a value on each side");
    left = coalesce_left(tv, i - 1, a);
    if (left > a && tok_is(tv, left - 1, "??")) return; /* a ?? (b ?? c): added with the outer one */
    n = ir_add_node(p->ir, N_COALESCE, left, coalesce_right(tv, i + 1, b), parent);
    p->ir->nodes[n].tok_a = i;
    ir_add_child(p->ir, parent, n);
    /* right-associative: each further `??` covers the rest */
    for (;;) {
        size_t last = (size_t)p->ir->nodes[n].last_tok, j = i + 1, start = i + 1;
        while (j <= last && !tok_is(tv, j, "??")) {
            if (tok_is(tv, j, "(") || tok_is(tv, j, "[") || tok_is(tv, j, "{")) j = find_matching(p, j, last + 1);
            j++;
        }
        if (j > last) break;
        n = ir_add_node(p->ir, N_COALESCE, start, last, parent);
        p->ir->nodes[n].tok_a = j;
        ir_add_child(p->ir, parent, n);
        i = j;
    }
}

/* ------------------------------------------------------------------------- */
/* Scan                                                                       */
/* ------------------------------------------------------------------------- */

/* From `$"...{` to the matching `}..."`. Its expressions are parsed by the
   caller. */
static void parse_interp_string(Parser *p, int64_t parent, size_t i, size_t b) {
    const TokenVec *tv = &p->ir->tokens;
    size_t j;
    int depth = 0;
    int64_t n;
    for (j = i; j <= b; ++j) {
        if (tv->v[j].kind == TK_INTERP_BEGIN) depth++;
        else if (tv->v[j].kind == TK_INTERP_END && --depth == 0) break;
    }
    if (j > b) ir_die_at(p->ir, i, "unterminated interpolated string");
    n = ir_add_node(p->ir, N_INTERP_STRING, i, j, parent);
    ir_add_child(p->ir, parent, n);
}

/* Goes through code token by token and creates a node for each construct.
   Nested constructs are found naturally: the scan continues inside the node
   it has just created. */
void add_expr_nodes(Parser *p, int64_t parent, size_t a, size_t b) {
    const TokenVec *tv = &p->ir->tokens;
    size_t i;
    if (a > b || b >= tv->n) return;
    for (i = a; i <= b; ++i) {
        const char *t = pt(p, i);
        uint32_t kind = pk(p, i);
        size_t end;
        if (kind == TK_INTERP_BEGIN) { parse_interp_string(p, parent, i, b); continue; }
        if (kind == TK_STRING && t[0] == '$') { /* no expression: still $"..." */
            int64_t n = ir_add_node(p->ir, N_INTERP_STRING, i, i, parent);
            ir_add_child(p->ir, parent, n);
            continue;
        }
        if (kind == TK_PUNCT) {
            if (!strcmp(t, "?->")) parse_null_safe(p, parent, i, a, b);
            else if (!strcmp(t, "??")) parse_coalesce(p, parent, i, a, b);
            else if (!strcmp(t, "[")) parse_named_lambda(p, parent, i, b);
            else if (!strcmp(t, "@")) ir_die_at(p->ir, i, "decorators cannot be used inside an expression or a function body");
            continue;
        }
        if (kind != TK_IDENTIFIER) continue;
        if (!strcmp(t, "match") && at_operand_start(tv, i) && parse_match(p, parent, i, b)) continue;
        if ((!strcmp(t, "safe") || !strcmp(t, "unsafe")) && at_statement_start(tv, i) && parse_safe_block(p, parent, i, b)) continue;
        if (!strcmp(t, "spawn") && at_operand_start(tv, i) && parse_spawn(p, parent, i, b, at_statement_start(tv, i))) continue;
        if (!strcmp(t, "parallel") && at_statement_start(tv, i) && parse_parallel(p, parent, i, b)) continue;
        if (!strcmp(t, "gpu") && at_statement_start(tv, i) && parse_gpu_for(p, parent, i, b)) continue;
        if (!strcmp(t, "lock") && at_statement_start(tv, i) && parse_lock(p, parent, i, b)) continue;
        if (!strcmp(t, "try") && parse_try(p, parent, i, b)) continue;
        if (!strcmp(t, "defer") && at_statement_start(tv, i) && parse_defer(p, parent, i, b)) continue;
        if ((!strcmp(t, "struct") || !strcmp(t, "class") || !strcmp(t, "union")) && at_statement_start(tv, i)) {
            end = parse_class(p, i, b, parent, NULL);
            if (end != TOK_NONE) i = end;
            continue;
        }
        if (!strcmp(t, "enum") && at_statement_start(tv, i)) {
            end = parse_enum(p, i, b, parent, NULL);
            if (end != TOK_NONE) i = end;
            continue;
        }
        if (!strcmp(t, "get_member") && i > a && (tok_is(tv, i - 1, ".") || tok_is(tv, i - 1, "->") || tok_is(tv, i - 1, "?->")) &&
            tok_is(tv, i + 1, "(")) { parse_get_member(p, parent, i, a, b); continue; }
        if (!tok_is_ident(tv, i)) continue;
        if (i > a && tok_is(tv, i - 1, "::") && i >= a + 2 && tok_is_ident(tv, i - 2)) continue; /* inside a qualified name */
        end = parse_call(p, parent, i, b);
        if (end != TOK_NONE) i = end;
    }
}
