/*
 * CodeGen/EmitProperties.c
 *
 * Property accessors and property accesses.
 *
 * `property x { get {...} set {...} }` becomes the methods get_x() and
 * set_x(value); object.x becomes a call to one of them. When the class of the
 * object is not known to cxxe (templates, auto results...), the access is
 * written as stde::detail::pick(f, g, object): the C++ compiler calls f, which
 * uses the accessors, if the object has them, and otherwise g, which uses the
 * plain member.
 */

#include "Core/Common.h"
#include "CodeGen/CodeGenInternal.h"
#include "Core/Memory.h"
#include "Parser/ParserInternal.h"

/* ------------------------------------------------------------------------- */
/* Declarations                                                               */
/* ------------------------------------------------------------------------- */

/* Type of the property: the written one, or that of the variable it wraps
   without storage specifiers. */
static char *property_type(const IR *ir, const IRNode *prop) {
    const char *t = prop->type;
    int64_t c;
    Str o;
    if (!(prop->flags & NF_PROPERTY_COMPUTED)) {
        for (c = ir->nodes[prop->parent].first_child; c >= 0; c = ir->nodes[c].next_sibling) {
            const IRNode *f = &ir->nodes[c];
            if (f->kind != N_FIELD_DECL || !f->name || strcmp(f->name, prop->name)) continue;
            if (f->flags & NF_ARRAY) ir_die_at(ir, prop->first_tok, "property '%s' cannot wrap an array: use std::array", prop->name);
            t = f->type;
            break;
        }
    }
    str_init(&o);
    str_put(&o, t);
    str_trim_ascii(&o);
    for (;;) {
        static const char *const words[] = { "mutable", "inline", "volatile", "const", NULL };
        size_t k, l = 0;
        for (k = 0; words[k]; ++k) {
            l = strlen(words[k]);
            if (!strncmp(o.data, words[k], l) && isspace((unsigned char)o.data[l])) break;
        }
        /* `const T*` and `const T&` keep their const. */
        if (!words[k] || (!strcmp(words[k], "const") && (strchr(o.data, '*') || strchr(o.data, '&')))) break;
        memmove(o.data, o.data + l, o.len - l + 1);
        o.len -= l;
        str_trim_ascii(&o);
    }
    return str_take(&o);
}

/* get { ... } -> T get_x() const { ... }, set { ... } -> void set_x(T
   cxxe_value) { ... } */
static void emit_accessor(Emit *e, const IRNode *prop, const IRNode *block, const char *type, const char *attributes) {
    int setter = block->kind == N_PROPERTY_SET;
    put_trivia(e, (size_t)block->first_tok);
    /* Getters are const so that properties can be read through const objects
       and references (use `mutable` variables for caches). */
    put(e, attributes);
    if (setter) putf(e, "void set_%s(%s cxxe_value) ", prop->name, type);
    else putf(e, "%s get_%s() const ", type, prop->name);
    e->accessor = prop->name;
    e->in_setter = setter;
    emit_range(e, (size_t)block->tok_a, (size_t)block->last_tok);
    e->accessor = NULL;
    e->in_setter = 0;
}

/* The accessors replace the property where it was written, so they have its
   access (public, private). */
void emit_property(Emit *e, const IRNode *prop) {
    char *type = property_type(e->ir, prop), *attributes = property_attributes(e, prop);
    int64_t c;
    for (c = prop->first_child; c >= 0; c = e->ir->nodes[c].next_sibling) {
        const IRNode *n = &e->ir->nodes[c];
        if (n->kind == N_PROPERTY_GET || n->kind == N_PROPERTY_SET) emit_accessor(e, prop, n, type, attributes);
    }
    put_trivia(e, (size_t)prop->last_tok);
    free(attributes);
    free(type);
}

/* ------------------------------------------------------------------------- */
/* Accesses                                                                   */
/* ------------------------------------------------------------------------- */

typedef struct {
    char *object;      /* "a.b", ready to be followed by sep */
    const char *sep;   /* "." or "->" */
    const char *name;
    char *value;       /* right-hand side, NULL when there is none */
    char op[4];        /* "" for `=`, "+" for `+=`, `++`... */
    int atomic_value;  /* a single token: needs no parentheses */
    int simple;        /* the object can be evaluated twice */
    int statement;     /* the value of the expression is not used */
    int read_directly; /* wraps a variable and has no getter */
} Access;

/* Can the object be written twice in the generated code? Only names and
   members: a call would run twice. */
static int is_simple_object(const TokenVec *tv, size_t a, size_t b) {
    size_t i;
    for (i = a; i <= b; ++i)
        if (!tok_is_word(tv, i) && !tok_is(tv, i, ".") && !tok_is(tv, i, "->") && !tok_is(tv, i, "::")) return 0;
    return 1;
}

/* a + b + c, in a new string. */
static char *join3(const char *a, const char *b, const char *c) {
    Str s;
    str_init(&s);
    str_put(&s, a);
    str_put(&s, b);
    str_put(&s, c);
    return str_take(&s);
}

/* object.get_x() or, without getter, object.x */
static void put_read(Emit *e, const Access *x, const char *object) {
    putf(e, x->read_directly ? "%s%s%s" : "%s%sget_%s()", object, x->sep, x->name);
}

/* Access to a property known at translation time. */
static void emit_known(Emit *e, const Access *x, NodeKind kind, int postfix) {
    if (kind == N_PROPERTY_ACCESS) { put_read(e, x, x->object); return; }
    if (x->statement && (x->simple || (kind == N_ASSIGN_EXPR && !*x->op))) {
        putf(e, "%s%sset_%s(", x->object, x->sep, x->name);
        if (*x->op) { put_read(e, x, x->object); putf(e, " %s ", x->op); }
        if (kind == N_UNARY_EXPR) put(e, "1");
        else putf(e, *x->op && !x->atomic_value ? "(%s)" : "%s", x->value);
        put(e, ")");
        return;
    }
    if (kind == N_ASSIGN_EXPR && !*x->op && x->simple) { /* d.x = c.x = 7 */
        putf(e, "(%s%sset_%s(%s), ", x->object, x->sep, x->name, x->value);
        put_read(e, x, x->object);
        put(e, ")");
        return;
    }
    put(e, kind == N_ASSIGN_EXPR ? "[](auto&& cxxe_o, auto&& cxxe_v) { " : "[](auto&& cxxe_o) { ");
    if (postfix) { put(e, "auto cxxe_old = "); put_read(e, x, "cxxe_o"); put(e, "; "); }
    putf(e, "cxxe_o%sset_%s(", x->sep, x->name);
    if (*x->op) { put_read(e, x, "cxxe_o"); putf(e, " %s ", x->op); }
    put(e, kind == N_ASSIGN_EXPR ? "cxxe_v" : "1");
    put(e, "); return ");
    if (postfix) put(e, "cxxe_old"); else put_read(e, x, "cxxe_o");
    putf(e, "; }(%s", x->object);
    if (kind == N_ASSIGN_EXPR) putf(e, ", %s", x->value);
    put(e, ")");
}

/* Access that only the C++ compiler can classify. */
static void emit_maybe(Emit *e, const Access *x, NodeKind kind, int postfix, const char *op_text) {
    const char *s = x->sep, *n = x->name;
    e->needs_runtime = 1;
    if (kind == N_PROPERTY_ACCESS) {
        putf(e, "stde::detail::pick([](auto&& cxxe_o) -> decltype(cxxe_o%sget_%s()) { return cxxe_o%sget_%s(); }, "
                "[](auto&& cxxe_o) -> decltype((cxxe_o%s%s)) { return (cxxe_o%s%s); }, %s)", s, n, s, n, s, n, s, n, x->object);
        return;
    }
    if (kind == N_ASSIGN_EXPR) {
        const char *get = *x->op ? "get" : "";
        if (*x->value == '{') { putf(e, "%s%s%s %s %s", x->object, s, n, op_text, x->value); return; }
        putf(e, "stde::detail::pick([](auto&& cxxe_o, auto&& cxxe_v) -> ");
        if (x->statement) putf(e, "decltype(cxxe_o%sset_%s(", s, n);
        else putf(e, "std::decay_t<decltype(cxxe_o%sset_%s(", s, n);
        if (*get) putf(e, "cxxe_o%sget_%s() %s ", s, n, x->op);
        putf(e, "cxxe_v)");
        if (x->statement) put(e, ") { "); else putf(e, ", cxxe_o%sget_%s())> { ", s, n);
        putf(e, "cxxe_o%sset_%s(", s, n);
        if (*get) putf(e, "cxxe_o%sget_%s() %s ", s, n, x->op);
        put(e, "cxxe_v); ");
        if (!x->statement) putf(e, "return cxxe_o%sget_%s(); ", s, n);
        putf(e, "}, [](auto&& cxxe_o, auto&& cxxe_v) -> decltype(auto) { return cxxe_o%s%s %s std::forward<decltype(cxxe_v)>(cxxe_v); }, ", s, n, op_text);
        putf(e, "%s, %s)", x->object, x->value);
        return;
    }
    putf(e, "stde::detail::pick([](auto&& cxxe_o) -> std::decay_t<decltype(cxxe_o%sset_%s(cxxe_o%sget_%s() %s 1), cxxe_o%sget_%s())> { ", s, n, s, n, x->op, s, n);
    putf(e, "auto cxxe_old = cxxe_o%sget_%s(); cxxe_o%sset_%s(cxxe_old %s 1); return ", s, n, s, n, x->op);
    if (postfix) put(e, "cxxe_old"); else putf(e, "cxxe_o%sget_%s()", s, n);
    putf(e, "; }, [](auto&& cxxe_o) -> decltype(auto) { return %scxxe_o%s%s%s; }, %s)", postfix ? "" : op_text, s, n, postfix ? op_text : "", x->object);
}

/* Prepares the pieces of `object.name op value`, then lets emit_known or
   emit_maybe write them, according to what cxxe knows of the object. */
void emit_property_operation(Emit *e, const IRNode *node) {
    const TokenVec *tv = &e->ir->tokens;
    size_t sep = (size_t)node->tok_a, first = (size_t)node->first_tok, name = sep + 1;
    const IRNode *prop = node->aux < e->ir->node_count ? &e->ir->nodes[node->aux] : NULL;
    const char *op_text = node->tok_b == UINT64_MAX ? "" : tok_text(tv, (size_t)node->tok_b);
    int prefix = node->kind == N_UNARY_EXPR && node->tok_b < sep, null_safe = tok_is(tv, sep, "?->"), postfix;
    Access x;
    memset(&x, 0, sizeof(x));
    if (prefix) first++;
    x.sep = tok_is(tv, sep, ".") ? "." : "->";
    x.name = tok_text(tv, name);
    if (null_safe) x.object = xstrdup0("cxxe_p");
    else {
        char *text = range_text(e, first, sep - 1);
        int linked = first > 0 && tok_is(tv, first - 1, "?->");
        x.object = linked ? join3("cxxe_p->", text, "") : xstrdup0(text);
        free(text);
    }
    x.simple = null_safe || is_simple_object(tv, first, sep - 1);
    x.statement = tok_is_statement(tv, (size_t)node->first_tok, (size_t)node->last_tok);
    x.read_directly = prop && !property_has_get(e->ir, prop);
    if (node->kind == N_ASSIGN_EXPR) {
        x.value = range_text(e, (size_t)node->tok_b + 1, (size_t)node->last_tok);
        x.atomic_value = node->last_tok == node->tok_b + 1;
        memcpy(x.op, op_text, strlen(op_text) - 1); /* "<<=" -> "<<" */
    } else if (node->kind == N_UNARY_EXPR) x.op[0] = op_text[0];

    postfix = node->kind == N_UNARY_EXPR && !prefix;
    if (prop) emit_known(e, &x, node->kind, postfix);
    else emit_maybe(e, &x, node->kind, postfix, op_text);
    free(x.object);
    free(x.value);
}
