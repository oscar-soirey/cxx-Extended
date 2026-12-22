/*
 * CodeGen/EmitAttributes.c
 *
 * Features that only insert text next to a declaration:
 *   @deprecated, @experimental -> [[deprecated(...)]]
 *   @since                     -> nothing (documentation, read by tools)
 *   @serializable              -> a cxxe_reflect() member listing the fields
 */

#include "Core/Common.h"
#include "CodeGen/CodeGenInternal.h"
#include "Core/Memory.h"
#include "Sema/Resolve.h"
#include "Sema/TypeLookup.h"

/* Token in front of which an attribute applies to declaration n. */
static size_t attribute_position(const IR *ir, const IRNode *n) {
    const TokenVec *tv = &ir->tokens;
    size_t i = (size_t)n->first_tok;
    if (is_class_kind(n->kind)) return i + 1; /* class [[x]] C */
    if (n->kind == N_ENUM) return tok_is(tv, i + 1, "class") || tok_is(tv, i + 1, "struct") ? i + 2 : i + 1;
    if (n->kind == N_ENUMERATOR) return i + 1; /* A [[x]] = 1 */
    if (n->kind == N_USING_DECL) return i + 2; /* using T [[x]] = ... */
    return i;
}

/* C++ attribute for a lifecycle decorator: @deprecated("x") ->
   [[deprecated("x")]], @experimental("x") -> CXXE_EXPERIMENTAL("x"). */
static char *attribute_text(Emit *e, const IRNode *d) {
    size_t close = (size_t)d->last_tok;
    int experimental = !strcmp(d->name, "experimental");
    char *message = NULL;
    Str s;
    if (tok_is(&e->ir->tokens, close, ")") && tok_match(&e->ir->tokens, close) + 1 < close)
        message = range_text(e, tok_match(&e->ir->tokens, close) + 1, close - 1);
    str_init(&s);
    if (experimental) {
        /* CXXE_EXPERIMENTAL is a [[deprecated]] warning unless
           CXXE_ALLOW_EXPERIMENTAL is defined. */
        e->needs_runtime = 1;
        str_put(&s, "CXXE_EXPERIMENTAL(");
        str_put(&s, message ? message : "\"this interface may change\"");
        str_put(&s, ") ");
    } else {
        str_put(&s, "[[deprecated");
        if (message) { str_put(&s, "("); str_put(&s, message); str_put(&s, ")"); }
        str_put(&s, "]] ");
    }
    free(message);
    return str_take(&s);
}

/* The attributes go at the start of the declaration, before the decorator
   that is removed: they are inserted in front of a token. */
void plan_lifecycle_attributes(Emit *e) {
    const IR *ir = e->ir;
    size_t i;
    for (i = 0; i < ir->node_count; ++i) {
        const IRNode *d = &ir->nodes[i], *target;
        if (d->kind != N_DECORATOR || !(d->flags & NF_DECORATOR_LIFECYCLE) || (d->flags & NF_EXTERNAL_DECL) || !strcmp(d->name, "since")) continue;
        target = &ir->nodes[d->aux];
        if (target->kind == N_PROPERTY) continue; /* written by emit_property */
        add_insertion(e, attribute_position(ir, target), attribute_text(e, d));
    }
}

/* A property gives two methods: its attributes are repeated on both. */
char *property_attributes(Emit *e, const IRNode *prop) {
    int64_t c;
    Str s;
    str_init(&s);
    for (c = prop->first_child; c >= 0; c = e->ir->nodes[c].next_sibling) {
        const IRNode *d = &e->ir->nodes[c];
        char *text;
        if (d->kind != N_DECORATOR || !(d->flags & NF_DECORATOR_LIFECYCLE) || !strcmp(d->name, "since")) continue;
        text = attribute_text(e, d);
        str_put(&s, text);
        free(text);
    }
    return str_take(&s);
}

/* template <class S, class V> static void cxxe_reflect(S& self, V& visitor)
   calls visitor(name, field) for every variable, bases first. <json> and other
   serializers are visitors. */
void plan_serializers(Emit *e) {
    const IR *ir = e->ir;
    size_t i;
    for (i = 0; i < ir->node_count; ++i) {
        const IRNode *cls = &ir->nodes[i];
        int64_t c;
        const char *bases = cls->type;
        Str s;
        if (!(cls->flags & NF_SERIALIZABLE) || (cls->flags & NF_EXTERNAL_DECL)) continue;
        str_init(&s);
        str_put(&s, " public: template <class CxxeSelf, class CxxeVisitor> static void cxxe_reflect([[maybe_unused]] CxxeSelf& cxxe_self, [[maybe_unused]] CxxeVisitor& cxxe_visitor) { ");
        while (bases && *bases) { /* "public A, private B<int>" */
            const char *p = bases, *w;
            int depth = 0;
            char *base;
            while (*p && (depth || *p != ',')) { if (*p == '<' || *p == '(') depth++; else if (*p == '>' || *p == ')') depth--; p++; }
            base = xstrndup0(bases, (size_t)(p - bases));
            for (w = base;;) {
                while (isspace((unsigned char)*w)) w++;
                if (!strncmp(w, "public ", 7)) w += 7;
                else if (!strncmp(w, "protected ", 10)) w += 10;
                else if (!strncmp(w, "private ", 8)) w += 8;
                else if (!strncmp(w, "virtual ", 8)) w += 8;
                else break;
            }
            str_put(&s, "cxxe_visitor.template base<");
            str_put(&s, w);
            str_put(&s, ">(cxxe_self); ");
            free(base);
            bases = *p ? p + 1 : p;
        }
        for (c = cls->first_child; c >= 0; c = ir->nodes[c].next_sibling) {
            const IRNode *f = &ir->nodes[c];
            if (f->kind != N_FIELD_DECL || !f->name || !*f->name || (f->type && strstr(f->type, "static"))) continue;
            str_put(&s, "cxxe_visitor(\"");
            str_put(&s, f->name);
            str_put(&s, "\", cxxe_self.");
            str_put(&s, f->name);
            str_put(&s, "); ");
        }
        str_put(&s, "} ");
        add_insertion(e, tok_match(&ir->tokens, (size_t)cls->tok_b), str_take(&s));
    }
}
