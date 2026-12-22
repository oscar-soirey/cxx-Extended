/*
 * Sema/NamedArgs.c
 *
 * Binding of name=value arguments to parameters (see Resolve.h).
 */

#include "Core/Common.h"
#include "Sema/Resolve.h"
#include "Core/Memory.h"
#include "Lexer/TokenNav.h"
#include "Parser/ParserInternal.h"
#include "Sema/TypeLookup.h"

int node_is_named_call(const IR *ir, int64_t id) {
    return nth_child(ir, &ir->nodes[id], N_NAMED_ARG, 0) >= 0;
}

static int is_callable_decl_kind(NodeKind k) {
    return k == N_FUNCTION || k == N_METHOD || k == N_CONSTRUCTOR || k == N_OPERATOR_FUNCTION || k == N_LAMBDA;
}

/* `a::b::c` ends with `b::c` on a `::` boundary. */
static int qualified_suffix(const char *full, const char *suffix) {
    size_t fl = strlen(full), sl = strlen(suffix);
    if (sl > fl || strcmp(full + fl - sl, suffix) != 0) return 0;
    return sl == fl || (fl - sl >= 2 && full[fl - sl - 1] == ':');
}

/* Type written at the start of the declaration `T a, b(...)` whose later
   declarator is at `first`, or TOK_NONE. */
static size_t declared_type_end(const TokenVec *tv, size_t first) {
    size_t i = first - 1, end;
    while (i > 0) {
        if (tok_is(tv, i, ")") || tok_is(tv, i, "]") || tok_is(tv, i, "}")) {
            size_t m = tok_match(tv, i);
            if (m == TOK_NONE || m == 0) return TOK_NONE;
            if (tok_is(tv, i, "}") && !tok_is(tv, i + 1, ",")) break; /* end of the previous block */
            i = m - 1;
            continue;
        }
        if (tok_is(tv, i, "(") || tok_is(tv, i, "[")) return TOK_NONE;
        if (tok_is(tv, i, ";") || tok_is(tv, i, "{")) break;
        i--;
    }
    i = i ? i + 1 : 0;
    while (tok_is(tv, i, "const") || tok_is(tv, i, "static") || tok_is(tv, i, "constexpr")) i++;
    if (!tok_is_ident(tv, i)) return TOK_NONE;
    for (end = i; tok_is(tv, end + 1, "::") && tok_is_ident(tv, end + 2);) end += 2;
    if (tok_is(tv, end + 1, "<")) end = tok_template_close(tv, end + 1, first);
    return end != TOK_NONE && tok_is_ident(tv, end + 1) ? end : TOK_NONE;
}

/* Class constructed by the call: `Type(...)`, `Type{...}`, `Type name(...)`,
   `Box<int> name{...}`. -1 when it is not a construction. */
static int64_t constructed_class(const IR *ir, const IRNode *call) {
    const TokenVec *tv = &ir->tokens;
    size_t first = (size_t)call->first_tok, last, start;
    int64_t body = enclosing_body(ir, first), cls;
    const char *scope = body >= 0 && ir->nodes[body].qualified ? ir->nodes[body].qualified : "";
    if (first >= tv->n) return -1;
    last = first > 0 ? first - 1 : TOK_NONE;
    if (last != TOK_NONE && tok_is(tv, last, ",")) last = declared_type_end(tv, first);
    if (last != TOK_NONE && (tok_is_ident(tv, last) || tok_is(tv, last, ">") || tok_is(tv, last, ">>"))) {
        Str name;
        if (!tok_is_ident(tv, last)) {
            last = tok_template_open(tv, last, 0);
            if (last == TOK_NONE || last == 0) return -1;
            last--;
        }
        start = last;
        while (start >= 2 && tok_is(tv, start - 1, "::") && tok_is_ident(tv, start - 2)) start -= 2;
        str_init(&name);
        for (; start <= last; ++start) str_put(&name, tok_text(tv, start));
        cls = find_class(ir, name.data, scope);
        str_free(&name);
        return cls;
    }
    if (first > 0 && (tok_is(tv, first - 1, ".") || tok_is(tv, first - 1, "->") || tok_is(tv, first - 1, "?->"))) return -1;
    return call->qualified ? find_class(ir, call->qualified, scope) : -1;
}

/* Does the declaration `fn` match the callee? */
static int callee_matches(const IR *ir, const IRNode *call, const IRNode *fn, int64_t cls) {
    if (!is_callable_decl_kind(fn->kind) || !fn->name) return 0;
    if (cls >= 0) {
        const char *owner = ir->nodes[cls].qualified;
        size_t ol = strlen(owner);
        return fn->kind == N_CONSTRUCTOR && fn->qualified && !strncmp(fn->qualified, owner, ol) && !strncmp(fn->qualified + ol, "::", 2) &&
               !strcmp(fn->qualified + ol + 2, fn->name);
    }
    if (!call->name || strcmp(call->name, fn->name) != 0) return 0;
    /* A qualified call (ns::f, Type::create) must agree with the declaration. */
    if (call->qualified && strstr(call->qualified, "::") && fn->qualified)
        return qualified_suffix(fn->qualified, call->qualified) || (call->resolved_name && qualified_suffix(fn->qualified, call->resolved_name));
    return 1;
}

/* Parameters of a function, or fields of an aggregate class. */
static int is_parameter_of(const IRNode *owner, const IRNode *n) {
    if (is_class_kind(owner->kind)) return n->kind == N_FIELD_DECL && !(n->type && strstr(n->type, "static"));
    return n->kind == N_PARAM_DECL;
}

/* All the parameters in order. *variadic: there is a parameter pack or
   `...`. */
static size_t collect_params(const IR *ir, const IRNode *fn, int64_t **out, int *variadic) {
    size_t n = 0;
    int64_t c, *v = NULL;
    *variadic = 0;
    for (c = fn->first_child; c >= 0; c = ir->nodes[c].next_sibling) {
        const IRNode *pn = &ir->nodes[c];
        if (!is_parameter_of(fn, pn)) continue;
        if (!(pn->flags & NF_PARAM_HAS_DEFAULT) && pn->type && strstr(pn->type, "...")) *variadic = 1;
        v = (int64_t *)xrealloc(v, (n + 1) * sizeof(*v));
        v[n++] = c;
    }
    *out = v;
    return n;
}

int64_t function_param_by_name(const IR *ir, const IRNode *fn, const char *name, size_t *index_out) {
    size_t idx = 0;
    int64_t p;
    for (p = fn->first_child; p >= 0; p = ir->nodes[p].next_sibling) {
        if (!is_parameter_of(fn, &ir->nodes[p])) continue;
        if (ir->nodes[p].name && name && strcmp(ir->nodes[p].name, name) == 0) {
            if (index_out) *index_out = idx;
            return p;
        }
        idx++;
    }
    return -1;
}

size_t function_param_count(const IR *ir, const IRNode *fn) {
    return count_children(ir, fn, N_PARAM_DECL);
}

/* The index-th parameter, or -1. */
static int64_t param_at(const IR *ir, const IRNode *fn, size_t index) {
    int64_t c;
    for (c = fn->first_child; c >= 0; c = ir->nodes[c].next_sibling)
        if (is_parameter_of(fn, &ir->nodes[c]) && index-- == 0) return c;
    return -1;
}

/* Default value written on this very declaration. */
static char *own_default(const IR *ir, int64_t param) {
    const IRNode *p = param >= 0 ? &ir->nodes[param] : NULL;
    Str o;
    if (!p || !(p->flags & NF_HAS_INITIALIZER) || !p->value) return NULL;
    str_init(&o);
    str_put(&o, p->value);
    if (o.len && o.data[o.len - 1] == ';') o.data[--o.len] = 0;
    str_trim_ascii(&o);
    if (!o.len) { str_free(&o); return NULL; }
    return str_take(&o);
}

char *param_default_text(const IR *ir, const IRNode *fn, size_t index) {
    char *d = own_default(ir, param_at(ir, fn, index));
    size_t i, count = function_param_count(ir, fn);
    if (d || is_class_kind(fn->kind)) return d;
    /* Defaults usually live on the declaration in the header, not on the
       definition. */
    for (i = 0; i < ir_index(ir)->callable_n; ++i) {
        const IRNode *other = &ir->nodes[ir_index(ir)->callables[i]];
        if (other == fn || !is_callable_decl_kind(other->kind) || !other->qualified || !fn->qualified) continue;
        if (strcmp(other->qualified, fn->qualified) != 0 || function_param_count(ir, other) != count) continue;
        if ((d = own_default(ir, param_at(ir, other, index))) != NULL) return d;
    }
    return NULL;
}

/* Records why a candidate does not fit: the reason is shown if none does. */
static void explain(Str *why, const char *fmt, ...) {
    char buf[512];
    va_list ap;
    if (!why) return;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    why->len = 0;
    str_put(why, buf);
}

/* Binds each argument to a parameter of fn. Succeeds when every parameter is
   given or has a default value. */
static int try_candidate(const IR *ir, const IRNode *call, const IRNode *fn, NamedCallPlan *plan, Str *why) {
    int64_t *params = NULL, c;
    int variadic = 0, used = 0;
    size_t pc = collect_params(ir, fn, &params, &variadic), pos = 0, i, last_used = 0;
    int64_t *slot = (int64_t *)xcalloc(pc ? pc : 1, sizeof(*slot));
    const char *fname = fn->qualified ? fn->qualified : fn->name;
    for (i = 0; i < pc; ++i) slot[i] = -1;
    for (c = call->first_child; c >= 0; c = ir->nodes[c].next_sibling) {
        const IRNode *arg = &ir->nodes[c];
        if (arg->kind == N_NAMED_ARG) {
            size_t pi = SIZE_MAX;
            for (i = 0; i < pc; ++i)
                if (ir->nodes[params[i]].name && !strcmp(ir->nodes[params[i]].name, arg->name)) { pi = i; break; }
            if (pi == SIZE_MAX) { explain(why, "'%s' has no parameter named '%s'", fname, arg->name); goto fail; }
            if (slot[pi] >= 0) { explain(why, "parameter '%s' of '%s' is given more than once", arg->name, fname); goto fail; }
            slot[pi] = c;
        } else if (arg->kind == N_CALL_ARG) {
            while (pos < pc && slot[pos] >= 0) pos++;
            if (variadic) { explain(why, "named arguments cannot be combined with a variadic parameter list in a call to '%s'", fname); goto fail; }
            if (pos >= pc) { explain(why, "too many arguments in call to '%s'", fname); goto fail; }
            slot[pos++] = c;
        }
    }
    for (i = 0; i < pc; ++i) if (slot[i] >= 0) { last_used = i; used = 1; }
    for (i = 0; i < pc; ++i) {
        char *d;
        if (slot[i] >= 0) continue;
        if (is_class_kind(fn->kind) && i > last_used) continue; /* trailing fields keep their initialisers */
        d = param_default_text(ir, fn, i);
        if (d) { free(d); continue; }
        explain(why, "missing argument for %s '%s' of '%s'", is_class_kind(fn->kind) ? "field" : "parameter",
                ir->nodes[params[i]].name ? ir->nodes[params[i]].name : "?", fname);
        goto fail;
    }
    plan->fn = (int64_t)(fn - ir->nodes);
    plan->param_count = used ? last_used + 1 : 0;
    plan->slot = slot;
    free(params);
    return 1;
fail:
    free(slot);
    free(params);
    return 0;
}

/* f(x = 4) where x is a variable and not a parameter of f: plain C++. */
static int is_plain_assignment(const IR *ir, const IRNode *call, int64_t cls) {
    int64_t c;
    size_t i;
    for (c = call->first_child; c >= 0; c = ir->nodes[c].next_sibling) {
        const IRNode *arg = &ir->nodes[c];
        if (arg->kind != N_NAMED_ARG) continue;
        for (i = 0; i < ir_index(ir)->callable_n; ++i) {
            const IRNode *fn = &ir->nodes[ir_index(ir)->callables[i]];
            if (callee_matches(ir, call, fn, cls) && function_param_by_name(ir, fn, arg->name, NULL) >= 0) return 0;
        }
        if (!variable_is_visible(ir, (size_t)call->first_tok, arg->name)) return 0;
    }
    return 1;
}

/* Looks for a declaration that fits among the overloads. See Resolve.h for
   the result. */
int plan_named_call(const IR *ir, const IRNode *call, NamedCallPlan *plan, Str *why) {
    size_t i, candidates = 0;
    int64_t cls = constructed_class(ir, call);
    int braces = tok_is(&ir->tokens, (size_t)call->tok_a, "{");
    Str first_why;
    memset(plan, 0, sizeof(*plan));
    plan->fn = -1;
    str_init(&first_why);
    for (i = 0; i < ir_index(ir)->callable_n; ++i) {
        const IRNode *fn = &ir->nodes[ir_index(ir)->callables[i]];
        if (!callee_matches(ir, call, fn, cls)) continue;
        candidates++;
        if (try_candidate(ir, call, fn, plan, candidates == 1 ? &first_why : NULL)) { str_free(&first_why); return 1; }
    }
    if (!candidates && cls >= 0) { /* aggregate: the fields are the parameters */
        candidates++;
        if (try_candidate(ir, call, &ir->nodes[cls], plan, &first_why)) { str_free(&first_why); return 1; }
    }
    if (!candidates || (braces && cls < 0) || is_plain_assignment(ir, call, cls)) { str_free(&first_why); return 0; }
    if (why) {
        why->len = 0;
        if (candidates > 1) { str_put(why, "no overload of '"); str_put(why, call->name); str_put(why, "' accepts these arguments (first candidate: "); }
        str_put(why, first_why.data ? first_why.data : "invalid named arguments");
        if (candidates > 1) str_put(why, ")");
    }
    str_free(&first_why);
    return -1;
}

void named_call_plan_free(NamedCallPlan *plan) {
    free(plan->slot);
    memset(plan, 0, sizeof(*plan));
    plan->fn = -1;
}

/* Errors are reported here, before anything is written. */
void resolve_named_args(IR *ir) {
    size_t i, k;
    Str why;
    str_init(&why);
    for (i = 0; i < ir->node_count; ++i) {
        const IRNode *call = &ir->nodes[i];
        NamedCallPlan plan;
        int r;
        if (call->kind != N_FUNC_CALL || (call->flags & NF_EXTERNAL_DECL) || !node_is_named_call(ir, (int64_t)i)) continue;
        r = plan_named_call(ir, call, &plan, &why);
        if (r < 0) ir_die_at(ir, call->first_tok, "%s", why.data ? why.data : "invalid named arguments");
        if (r == 0 && tok_is(&ir->tokens, (size_t)call->tok_a, "(") && !is_plain_assignment(ir, call, -1))
            ir_warn_at(ir, call->first_tok, "no declaration of '%s' is visible: '%s(name=value)' is kept as a C++ assignment expression", call->name, call->name);
        for (k = 0; k < plan.param_count; ++k) if (plan.slot[k] >= 0) ir->nodes[plan.slot[k]].aux = k;
        named_call_plan_free(&plan);
    }
    str_free(&why);
}
