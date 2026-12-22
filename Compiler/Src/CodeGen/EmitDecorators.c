/*
 * CodeGen/EmitDecorators.c
 *
 * Custom decorators. The decorated function keeps its name and signature; its
 * original body becomes a local lambda and the decorator body runs around it:
 *
 *   int f(int a) { auto cxxe_fn1 = [&](int a) -> int { <body of f> }; <decorator body, func -> cxxe_fn1> }
 *
 * With several decorators the first one written is the outermost.
 */

#include "Core/Common.h"
#include "CodeGen/CodeGenInternal.h"
#include "Core/Memory.h"
#include "Frontend/IncludeResolver.h"
#include "Lexer/Lexer.h"
#include "Parser/Parser.h"
#include "Parser/ParserInternal.h"
#include "Sema/Properties.h"
#include "Sema/Resolve.h"

int is_decorated_function(const IR *ir, const IRNode *n) {
    int64_t c;
    for (c = n->first_child; c >= 0; c = ir->nodes[c].next_sibling)
        if (ir->nodes[c].kind == N_DECORATOR && (ir->nodes[c].flags & NF_DECORATOR_CUSTOM)) return 1;
    return 0;
}

/* The decorated function, in the pieces needed to rebuild it. */
typedef struct {
    const IRNode *fn;
    char *params;      /* parameter list, every parameter named */
    char *forward;     /* arguments forwarding those parameters */
    char *result;      /* return type, NULL when it is deduced by `auto` */
    int returns_void;
} Target;

/* Name of the index-th parameter; unnamed ones are called cxxe_arg<index>
   (see name_parameters). */
static const char *param_name(const IR *ir, const IRNode *fn, size_t index, char *buf, size_t cap) {
    const IRNode *p = &ir->nodes[nth_child(ir, fn, N_PARAM_DECL, index)];
    if (p->name && *p->name) return p->name;
    snprintf(buf, cap, "cxxe_arg%zu", index);
    return buf;
}

/* Unnamed parameters get a name, since they have to be forwarded. */
static void name_parameters(Emit *e, const IRNode *fn) {
    const TokenVec *tv = &e->ir->tokens;
    size_t k, n = count_children(e->ir, fn, N_PARAM_DECL);
    for (k = 0; k < n; ++k) {
        const IRNode *p = &e->ir->nodes[nth_child(e->ir, fn, N_PARAM_DECL, k)];
        size_t i, end = (size_t)p->last_tok;
        char text[64];
        if (p->type && strstr(p->type, "...") && !(p->name && *p->name)) ir_die_at(e->ir, p->first_tok, "a decorated function needs a name for its parameter pack (C variadic functions cannot be decorated)");
        if (p->name && *p->name) continue;
        for (i = (size_t)p->first_tok; i <= (size_t)p->last_tok; ++i) if (tok_is(tv, i, "=")) { end = i - 1; break; }
        if (tok_is(tv, end, "]") || tok_is(tv, end, ")")) ir_die_at(e->ir, p->first_tok, "a decorated function needs a name for this parameter");
        snprintf(text, sizeof(text), " cxxe_arg%zu", k);
        add_insertion(e, end + 1, xstrdup0(text));
    }
}

/* Can the parameter simply be passed on by name? Class types go through
   stde::detail::pass, which moves the types that cannot be copied. */
static int is_plain_type(const char *type) {
    static const char *const words[] = { "int", "char", "bool", "float", "double", "long", "short", "unsigned", "signed", "size_t", NULL };
    size_t k, n = strlen(type);
    while (n && isspace((unsigned char)type[n - 1])) n--;
    if (n && type[n - 1] == '*') return 1;
    if (n && type[n - 1] == '&') return !(n > 1 && type[n - 2] == '&');
    while (isspace((unsigned char)*type)) type++;
    if (!strncmp(type, "const ", 6)) type += 6;
    for (k = 0; words[k]; ++k) if (!strncmp(type, words[k], strlen(words[k])) && !isalnum((unsigned char)type[strlen(words[k])]) && type[strlen(words[k])] != '_') return 1;
    return 0;
}

/* `a, stde::detail::pass<...>(b)`: what replaces the dots of func(...). */
static char *forward_arguments(Emit *e, const IRNode *fn) {
    size_t k, n = count_children(e->ir, fn, N_PARAM_DECL);
    Str s;
    str_init(&s);
    for (k = 0; k < n; ++k) {
        const IRNode *p = &e->ir->nodes[nth_child(e->ir, fn, N_PARAM_DECL, k)];
        char buf[64];
        const char *name = param_name(e->ir, fn, k, buf, sizeof(buf));
        if (k) str_put(&s, ", ");
        if (is_plain_type(p->type)) { str_put(&s, name); continue; }
        e->needs_runtime = 1;
        str_put(&s, "stde::detail::pass<decltype(");
        str_put(&s, name);
        str_put(&s, ")>(");
        str_put(&s, name);
        str_put(&s, ")");
        if (strstr(p->type, "...")) str_put(&s, "...");
    }
    return str_take(&s);
}

/* Return type without specifiers; the trailing one when there is one. */
static char *result_type_text(Emit *e, const IRNode *fn) {
    static const char *const specifiers[] = { "static", "inline", "virtual", "constexpr", "consteval", "extern", "friend", "explicit", NULL };
    const TokenVec *tv = &e->ir->tokens;
    size_t name = (size_t)fn->tok_a - 1, i = (size_t)fn->first_tok, close = tok_match(tv, (size_t)fn->tok_a), j;
    for (j = close + 1; j < (size_t)fn->tok_b; ++j) {
        if (!tok_is(tv, j, "->")) continue;
        close = j + 1;
        for (j = close; j < (size_t)fn->tok_b && !tok_is(tv, j, "override") && !tok_is(tv, j, "final") && !tok_is(tv, j, "requires"); ++j) {}
        return range_text(e, close, j - 1);
    }
    /* before the (qualified) name */
    if (tok_is(tv, name, ">") || tok_is(tv, name, ">>")) name = tok_template_open(tv, name, i) - 1;
    name = tok_postfix_start(tv, name, i);
    while (i < name) {
        if (tok_is(tv, i, "extern") && tv->v[i + 1].kind == TK_STRING) { i += 2; continue; } /* extern "C" */
        if (tok_is_any(tv, i, specifiers)) { i++; continue; }
        if (tok_is(tv, i, "[")) { i = tok_match(tv, i) + 1; continue; }
        break;
    }
    if (i >= name || tok_is(tv, i, "auto")) return NULL;
    return range_text(e, i, name - 1);
}

/* Return type of the function, NULL for a deduced one. See result_type_text. */
static char *result_type(Emit *e, const IRNode *fn) {
    size_t inserted = e->insert_n;
    char *r;
    e->insert_n = 0; /* no attribute inside the type */
    r = result_type_text(e, fn);
    e->insert_n = inserted;
    return r;
}

static int is_void(const char *type) {
    while (type && isspace((unsigned char)*type)) type++;
    return type && !strncmp(type, "void", 4) && !strchr(type, '*') && !isalnum((unsigned char)type[4]) && type[4] != '_';
}

static int returns_a_value(const TokenVec *tv, size_t a, size_t b) {
    for (; a <= b; ++a) if (tok_is(tv, a, "return") && !tok_is(tv, a + 1, ";")) return 1;
    return 0;
}

/* Body of decorator cd (a node of d->ir), applied by the use `use` (a node of
   e->ir). `callee` is what `func` calls. d is e itself, or a separate state
   when the decorator comes from an included header. */
static void emit_decorator_body(Emit *e, Emit *d, const IRNode *cd, const IRNode *use, const Target *t, const char *callee) {
    const IR *ir = e->ir;
    int64_t tpl_decl = nth_child(d->ir, cd, N_TEMPLATE, 0), tpl_use = nth_child(ir, use, N_DECORATOR_TEMPLATE, 0), target = nth_child(d->ir, cd, N_DECORATOR_TARGET, 0);
    size_t params = count_children(d->ir, cd, N_PARAM_DECL), k, s, a, owned_n = 0;
    size_t cap = params + 260;
    Substitution *subst = (Substitution *)xcalloc(cap, sizeof(*subst)), *saved = d->subst;
    char **owned = (char **)xcalloc(cap, sizeof(*owned));
    size_t saved_n = d->subst_n, n = 0;
    const char *saved_args = d->func_args;
    unsigned id = ++e->unique;

    subst[n].name = "func";
    subst[n++].text = callee;
    if (tpl_decl >= 0 && tpl_use >= 0) {
        for (k = 0; n < cap; ++k) {
            int64_t c = d->ir->nodes[tpl_decl].first_child, u = nth_child(ir, &ir->nodes[tpl_use], N_DECORATOR_TEMPLATE_ARG, k);
            size_t skip = k;
            while (c >= 0 && skip--) c = d->ir->nodes[c].next_sibling;
            if (c < 0 || u < 0) break;
            owned[owned_n] = range_text(e, (size_t)ir->nodes[u].first_tok, (size_t)ir->nodes[u].last_tok);
            subst[n].name = d->ir->nodes[c].name;
            subst[n++].text = owned[owned_n++];
        }
    }
    if (target >= 0 && !(d->ir->nodes[target].flags & NF_DECORATOR_VARIADIC)) {
        for (k = 0; k < count_children(d->ir, &d->ir->nodes[target], N_PARAM_DECL) && n < cap; ++k) {
            char buf[64];
            owned[owned_n] = xstrdup0(param_name(ir, t->fn, k, buf, sizeof(buf)));
            subst[n].name = d->ir->nodes[nth_child(d->ir, &d->ir->nodes[target], N_PARAM_DECL, k)].name;
            subst[n++].text = owned[owned_n++];
        }
    }
    /* Decorator parameters become local variables with a unique name. */
    for (k = 0; k < params && n < cap; ++k) {
        const IRNode *p = &d->ir->nodes[nth_child(d->ir, cd, N_PARAM_DECL, k)];
        char *value = NULL, *type, name[160];
        size_t type_last = (size_t)p->last_tok, i;
        if (decorator_argument(ir, use, p, k, &s, &a)) value = range_text(e, s, a);
        if (!p->name || !*p->name) { free(value); continue; }
        for (i = (size_t)p->first_tok; i <= (size_t)p->last_tok; ++i) if (tok_is(&d->ir->tokens, i, p->name)) { type_last = i - 1; break; }
        d->subst = subst;
        d->subst_n = n;
        type = range_text(d, (size_t)p->first_tok, type_last);
        if (!value) {
            for (i = type_last; i <= (size_t)p->last_tok; ++i) if (tok_is(&d->ir->tokens, i, "=")) { value = range_text(d, i + 1, (size_t)p->last_tok); break; }
        }
        snprintf(name, sizeof(name), "cxxe_%s%u", p->name, id);
        putf(e, "[[maybe_unused]] %s %s = %s; ", type, name, value ? value : "{}");
        free(type);
        free(value);
        owned[owned_n] = xstrdup0(name);
        subst[n].name = p->name;
        subst[n++].text = owned[owned_n++];
    }
    d->subst = subst;
    d->subst_n = n;
    d->func_args = t->forward;
    {
        char *body = NULL;
        size_t open = (size_t)cd->tok_b, close = (size_t)cd->last_tok;
        if (close > open + 1) body = range_text(d, open + 1, close - 1);
        put(e, "{ ");
        if (body) put(e, body);
        free(body);
        /* a trailing // comment must not swallow the brace */
        put(e, strchr(d->ir->tokens.v[close].trivia, '\n') ? "\n}" : " }");
    }
    d->subst = saved;
    d->subst_n = saved_n;
    d->func_args = saved_args;
    if (d != e && d->needs_runtime) e->needs_runtime = 1;
    for (k = 0; k < owned_n; ++k) free(owned[k]);
    free(owned);
    free(subst);
}

/* A decorator declared in a header owns no token here: parse its text again. */
static void emit_imported_decorator_body(Emit *e, const IRNode *cd, const IRNode *use, const Target *t, const char *callee) {
    IR sub;
    Emit d;
    size_t i;
    ir_init(&sub);
    sub.path = xstrdup0(cd->resolved_name && *cd->resolved_name ? cd->resolved_name : NULL);
    sub.source = (uint8_t *)xstrdup0(cd->value);
    sub.source_size = strlen(cd->value);
    ir_add_node(&sub, N_TRANSLATION_UNIT, 0, 0, -1);
    import_declarations(&sub, e->ir);
    lex_cpp(sub.source, sub.source_size, &sub.tokens);
    parse_source(&sub);
    resolve_named_args(&sub);
    resolve_properties(&sub);
    emit_init(&d, &sub, e->out);
    d.unique = e->unique + 1000; /* names must not collide with this file's */
    for (i = 0; i < sub.node_count; ++i)
        if (sub.nodes[i].kind == N_CUSTOM_DECORATOR && !(sub.nodes[i].flags & NF_EXTERNAL_DECL)) {
            emit_decorator_body(e, &d, &sub.nodes[i], use, t, callee);
            break;
        }
    emit_free(&d);
    ir_free(&sub);
}

/* Emits `{ ... }` running decorator `use` around `callee`. */
static void emit_wrapper(Emit *e, const IRNode *use, const Target *t, const char *callee) {
    const IRNode *cd = &e->ir->nodes[use->tok_a];
    int external = (cd->flags & NF_EXTERNAL_DECL) != 0, collects = 0;
    unsigned id = ++e->unique;
    char collector[64];
    if (is_void(cd->return_type) && !t->returns_void) {
        /* A void decorator around a function with a result: keep the result of
           the last func(...) call and return it. */
        if (external) collects = !strstr(cd->value, "return ");
        else collects = !returns_a_value(&e->ir->tokens, (size_t)cd->tok_b, (size_t)cd->last_tok);
    }
    put(e, "{ ");
    if (collects) {
        e->needs_runtime = 1;
        snprintf(collector, sizeof(collector), "cxxe_call%u", id);
        put(e, "stde::detail::Result<");
        if (t->result) put(e, t->result); else putf(e, "decltype(%s(%s))", callee, t->forward);
        putf(e, "> cxxe_result%u; auto %s = [&](auto&&... cxxe_a) -> decltype(auto) { return cxxe_result%u.set(%s(std::forward<decltype(cxxe_a)>(cxxe_a)...)); }; [&]() -> void { ",
             id, collector, id, callee);
        callee = collector;
    }
    if (external) emit_imported_decorator_body(e, cd, use, t, callee);
    else emit_decorator_body(e, e, cd, use, t, callee);
    if (collects) putf(e, " }(); return cxxe_result%u.take();", id);
    put(e, " }");
}

/* Rebuilds the function: its body becomes a lambda, then each decorator
   wraps the previous lambda, from the last one written to the first. */
void emit_decorated_function(Emit *e, const IRNode *fn) {
    const IR *ir = e->ir;
    const TokenVec *tv = &ir->tokens;
    int64_t uses[64], c;
    size_t n = 0, open = (size_t)fn->tok_a, close = tok_match(tv, open), body = (size_t)fn->tok_b, k;
    Target t;
    char callee[64];
    for (c = fn->first_child; c >= 0; c = ir->nodes[c].next_sibling) {
        if (ir->nodes[c].kind != N_DECORATOR || !(ir->nodes[c].flags & NF_DECORATOR_CUSTOM)) continue;
        if (n == 64) ir_die_at(ir, fn->first_tok, "too many custom decorators on function '%s'", fn->name);
        uses[n++] = c;
    }
    name_parameters(e, fn);
    memset(&t, 0, sizeof(t));
    t.fn = fn;
    t.params = close > open + 1 ? range_text(e, open + 1, close - 1) : xstrdup0("");
    if (close > open + 1 && !count_children(ir, fn, N_PARAM_DECL)) { free(t.params); t.params = xstrdup0(""); } /* (void) */
    else if (e->insert_n) { /* a name inserted after the last parameter falls outside the range */
        size_t i;
        for (i = 0; i < e->insert_n; ++i)
            if (e->insert[i].tok == close) { char *p = t.params; Str s; str_init(&s); str_put(&s, p); str_put(&s, e->insert[i].text); t.params = str_take(&s); free(p); }
    }
    t.forward = forward_arguments(e, fn);
    t.result = result_type(e, fn);
    t.returns_void = is_void(t.result);

    emit_range(e, (size_t)fn->first_tok, body - 1);
    put_trivia(e, body);
    put(e, "{ ");
    snprintf(callee, sizeof(callee), "cxxe_fn%u", ++e->unique);
    putf(e, "auto %s = [&](%s)%s%s ", callee, t.params, t.result ? " -> " : "", t.result ? t.result : "");
    emit_range(e, body, (size_t)fn->last_tok);
    put(e, "; ");
    for (k = n; k-- > 0;) {
        if (k) {
            char outer[64];
            snprintf(outer, sizeof(outer), "cxxe_fn%u", ++e->unique);
            putf(e, "auto %s = [&](%s)%s%s ", outer, t.params, t.result ? " -> " : "", t.result ? t.result : "");
            emit_wrapper(e, &ir->nodes[uses[k]], &t, callee);
            put(e, "; ");
            snprintf(callee, sizeof(callee), "%s", outer);
        } else emit_wrapper(e, &ir->nodes[uses[k]], &t, callee);
    }
    put(e, " }");
    free(t.params);
    free(t.forward);
    free(t.result);
}
