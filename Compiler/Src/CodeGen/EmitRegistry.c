/*
 * CodeGen/EmitRegistry.c
 *
 * Runtime reflection: registration of @register types, their @exposed members
 * and enums, factory calls and get_member.
 */

#include "Core/Common.h"
#include "CodeGen/CodeGenInternal.h"
#include "Core/Memory.h"
#include "Parser/ParserInternal.h"
#include "Sema/Resolve.h"
#include "Sema/TypeLookup.h"

/* ------------------------------------------------------------------------- */
/* What must be registered                                                    */
/* ------------------------------------------------------------------------- */

/* The file calls stde::enum_*, or serializes classes: their enum fields are
   written by name. */
static int uses_enum_functions(const IR *ir) {
    size_t i;
    for (i = 0; i < ir->node_count; ++i) if ((ir->nodes[i].flags & NF_SERIALIZABLE) && !(ir->nodes[i].flags & NF_EXTERNAL_DECL)) return 1;
    for (i = 2; i < ir->tokens.n; ++i)
        if (!strncmp(tok_text(&ir->tokens, i), "enum_", 5) || tok_is(&ir->tokens, i, "string_to_enum") || tok_is(&ir->tokens, i, "get_enum_info"))
            if (tok_is(&ir->tokens, i - 1, "::") && tok_is(&ir->tokens, i - 2, "stde")) return 1;
    return 0;
}

/* Enums are introspectable without @register when a file that needs their
   names can see their definition. */
static int is_reachable_enum(const IR *ir, const IRNode *en) {
    int64_t p;
    const IRNode *n = en;
    if (!en->name || !*en->name) return 0;
    for (p = en->parent; p >= 0; p = ir->nodes[p].parent) {
        const IRNode *owner = &ir->nodes[p];
        if (is_class_kind(owner->kind) && ((n->flags & NF_ACCESS_MASK) != NF_ACCESS_PUBLIC || !owner->name || !*owner->name)) return 0;
        if (owner->kind == N_NAMESPACE && (!owner->name || !*owner->name)) return 0;
        if (owner->kind != N_NAMESPACE && owner->kind != N_TRANSLATION_UNIT && owner->kind != N_LINKAGE_SPEC && !is_class_kind(owner->kind)) return 0;
        n = owner;
    }
    return 1;
}

static int must_register(const IR *ir, const IRNode *n, int enums) {
    if (n->kind == N_ENUM && enums && is_reachable_enum(ir, n)) return 1;
    return !(n->flags & NF_EXTERNAL_DECL) && (n->flags & NF_REGISTERED);
}

/* Each file has its own namespace, named after a hash of its content, so that
   several files can register classes in one program. NULL when the file has
   nothing to register. */
char *registry_namespace(const IR *ir) {
    size_t i;
    int enums = uses_enum_functions(ir);
    uint32_t hash = 2166136261u; /* FNV-1a of the source: unique per file, reproducible */
    char buf[64];
    for (i = 0; i < ir->node_count; ++i) if (must_register(ir, &ir->nodes[i], enums)) break;
    if (i == ir->node_count) return NULL;
    for (i = 0; i < ir->source_size; ++i) hash = (hash ^ ir->source[i]) * 16777619u;
    snprintf(buf, sizeof(buf), "cxxe_generated_%08" PRIx32, hash);
    return xstrdup0(buf);
}

/* ------------------------------------------------------------------------- */
/* Registration code                                                          */
/* ------------------------------------------------------------------------- */

/* .expose_field("name", reader, writer): the registry only knows the address
   of the object, these lambdas know its type. A const field or an array has
   no writer. */
static void emit_field(Emit *e, const char *type, const IRNode *f) {
    putf(e, ".expose_field(\"%s\", [](void* self) -> stde::DynamicValue { return stde::detail::read_field(static_cast<%s*>(self)->%s); }", f->name, type, f->name);
    if (!(f->type && strstr(f->type, "const") && !strchr(f->type, '*')) && !(f->flags & NF_ARRAY))
        putf(e, ", [](void* self, const std::any& value) { stde::detail::write_field(static_cast<%s*>(self)->%s, value); }", type, f->name);
    put(e, ")");
}

/* A property is read and written through its accessors. */
static void emit_property_member(Emit *e, const char *type, const IRNode *p) {
    int has_get = property_has_get(e->ir, p), computed = (p->flags & NF_PROPERTY_COMPUTED) != 0;
    if (computed && !has_get) ir_die_at(e->ir, p->first_tok, "@exposed property '%s' needs a getter", p->name);
    putf(e, ".expose_field(\"%s\", [](void* self) -> stde::DynamicValue { return stde::detail::read_field(static_cast<%s*>(self)->%s%s%s); }", p->name, type,
         has_get ? "get_" : "", p->name, has_get ? "()" : "");
    if (property_has_set(e->ir, p))
        putf(e, ", [](void* self, const std::any& value) { auto* object = static_cast<%s*>(self); object->set_%s(stde::detail::any_to<std::decay_t<decltype(object->%s%s%s)>>(value)); }",
             type, p->name, has_get ? "get_" : "", p->name, has_get ? "()" : "");
    put(e, ")");
}

/* "operator+" for operators, the name otherwise. */
static char *method_name(const IR *ir, const IRNode *m) {
    size_t i = (size_t)m->tok_a;
    Str s;
    if (m->kind != N_OPERATOR_FUNCTION) return xstrdup0(m->name);
    while (i > m->first_tok && !tok_is(&ir->tokens, i, "operator")) i--;
    str_init(&s);
    for (; i < (size_t)m->tok_a; ++i) str_put(&s, tok_text(&ir->tokens, i));
    return str_take(&s);
}

/* One invoker per accepted number of arguments: default values are applied by
   the C++ call. */
static void emit_method(Emit *e, const char *type, const IRNode *m) {
    const IR *ir = e->ir;
    size_t total = count_children(ir, m, N_PARAM_DECL), required = total, k, count;
    char *name = method_name(ir, m);
    while (required && (ir->nodes[nth_child(ir, m, N_PARAM_DECL, required - 1)].flags & NF_PARAM_HAS_DEFAULT)) required--;
    for (count = required; count <= total; ++count) {
        putf(e, ".expose_method(\"%s\", %zu, [](void* self, const std::vector<std::any>& args) -> stde::DynamicValue { (void)args; auto* object = static_cast<%s*>(self); ", name, count, type);
        for (k = 0; k < count; ++k) {
            const IRNode *p = &ir->nodes[nth_child(ir, m, N_PARAM_DECL, k)];
            Str pt;
            if (!p->type || !*p->type || strstr(p->type, "...") || strstr(p->type, "auto")) ir_die_at(ir, p->first_tok, "@exposed method '%s' has a parameter that cannot be passed at run time", name);
            str_init(&pt);
            str_put(&pt, p->type);
            str_trim_ascii(&pt);
            putf(e, "stde::detail::Argument<%s%s> a%zu(args[%zu]); ", !strcmp(pt.data, "dynamic") ? "stde::DynamicValue" : pt.data, p->flags & NF_ARRAY ? "*" : "", k, k);
            str_free(&pt);
        }
        put(e, "return stde::detail::call([&]() -> decltype(auto) { return object->");
        put(e, name);
        put(e, "(");
        for (k = 0; k < count; ++k) putf(e, "%sa%zu.get()", k ? ", " : "", k);
        put(e, "); }); })");
    }
    free(name);
}

/* Public bases, so that inherited members are found and Base* results are
   accepted. The runtime ignores the bases that are not registered. */
static void emit_bases(Emit *e, const IRNode *cls) {
    const char *t = cls->type;
    while (t && *t) {
        const char *p = t, *end, *leaf;
        int depth = 0, is_public = cls->kind != N_CLASS;
        while (*p && (depth || *p != ',')) { if (*p == '<' || *p == '(') depth++; else if (*p == '>' || *p == ')') depth--; p++; }
        for (;;) {
            while (isspace((unsigned char)*t)) t++;
            if (!strncmp(t, "public ", 7)) { is_public = 1; t += 7; }
            else if (!strncmp(t, "protected ", 10)) { is_public = 0; t += 10; }
            else if (!strncmp(t, "private ", 8)) { is_public = 0; t += 8; }
            else if (!strncmp(t, "virtual ", 8)) t += 8;
            else break;
        }
        /* `other::Base<int>` is also reachable as Derived::Base (injected
           class name), whatever the namespace of either class. */
        for (end = t; end < p && *end != '<'; ++end) {}
        while (end > t && isspace((unsigned char)end[-1])) end--;
        for (leaf = end; leaf > t && leaf[-1] != ':'; --leaf) {}
        if (is_public) {
            putf(e, ".base<%s::", cls->qualified);
            str_putn(e->out, leaf, (size_t)(end - leaf));
            put(e, ">()");
        }
        t = *p ? p + 1 : p;
    }
}

/* register_class<C>("C").expose_field(...).expose_method(...); */
static void emit_class(Emit *e, const IRNode *cls) {
    int64_t c, f;
    putf(e, "stde::register_class<%s>(\"%s\")", cls->qualified, cls->qualified);
    emit_bases(e, cls);
    for (c = cls->first_child; c >= 0; c = e->ir->nodes[c].next_sibling) {
        const IRNode *m = &e->ir->nodes[c];
        const IRNode *prop = NULL;
        if (!(m->flags & NF_EXPOSED)) continue;
        if (m->kind == N_METHOD || m->kind == N_OPERATOR_FUNCTION) { emit_method(e, cls->qualified, m); continue; }
        if (m->kind == N_PROPERTY) prop = m;
        else for (f = cls->first_child; f >= 0; f = e->ir->nodes[f].next_sibling)
            if (e->ir->nodes[f].kind == N_PROPERTY && !strcmp(e->ir->nodes[f].name, m->name)) prop = &e->ir->nodes[f];
        if (prop && (prop->flags & NF_ACCESS_MASK) == NF_ACCESS_PUBLIC) emit_property_member(e, cls->qualified, prop);
        else emit_field(e, cls->qualified, m);
    }
    put(e, "; ");
}

/* register_enum<E>("E").value("A", E::A)...; */
static void emit_enum(Emit *e, const IRNode *en) {
    int64_t c;
    putf(e, "stde::register_enum<%s>(\"%s\")", en->qualified, en->qualified);
    for (c = en->first_child; c >= 0; c = e->ir->nodes[c].next_sibling)
        if (e->ir->nodes[c].kind == N_ENUMERATOR) putf(e, ".value(\"%s\", %s::%s)", e->ir->nodes[c].name, en->qualified, e->ir->nodes[c].name);
    put(e, "; ");
}

/* register_all(), at the end of the file where every class is complete, and
   the static object that calls it at start-up. */
void emit_registry(Emit *e) {
    size_t i;
    int enums = uses_enum_functions(e->ir);
    putf(e, "\nnamespace %s { static void register_all() { static const bool done = [] { ", e->registry);
    for (i = 0; i < e->ir->node_count; ++i) {
        const IRNode *n = &e->ir->nodes[i];
        if (!must_register(e->ir, n, enums)) continue;
        if (n->kind == N_ENUM) emit_enum(e, n); else emit_class(e, n);
    }
    put(e, "return true; }(); (void)done; }\n[[maybe_unused]] static const bool registered = (register_all(), true); }\n");
}

/* ------------------------------------------------------------------------- */
/* Factory and member access                                                  */
/* ------------------------------------------------------------------------- */

int is_factory_call(const IRNode *n) {
    return n->kind == N_FUNC_CALL && n->qualified &&
           (!strcmp(n->qualified, "stde::factory_new") || !strcmp(n->qualified, "stde::factory_find") || !strcmp(n->qualified, "stde::factory_unique"));
}

/* Types of this file may be used before static initialisation reached them. */
static void open_registered(Emit *e) {
    e->needs_runtime = 1;
    if (e->registry) putf(e, "(%s::register_all(), ", e->registry);
}

/* The registry may be used while the program is still initialising its
   global variables: register_all() is called first. */
void emit_factory_call(Emit *e, const IRNode *node) {
    size_t open = (size_t)node->tok_a, close = (size_t)node->tok_b;
    open_registered(e);
    /* `new stde::factory_find("A")()` creates an instance */
    if (node->last_tok > node->tok_b) put(e, "stde::factory_new(");
    else emit_range(e, (size_t)node->first_tok, open);
    if (close > open + 1) { put_trivia(e, open + 1); emit_range(e, open + 1, close - 1); }
    put(e, e->registry ? "))" : ")");
}

/* object.get_member("x") -> stde::get_member(object, "x"), after
   register_all(). */
void emit_get_member(Emit *e, const IRNode *node) {
    size_t sep = (size_t)node->tok_a, open = (size_t)node->tok_b, close = (size_t)node->last_tok, first = (size_t)node->first_tok;
    open_registered(e);
    put(e, tok_is(&e->ir->tokens, sep, ".") ? "stde::get_member(" : "stde::detail::get_member_through(");
    if (tok_is(&e->ir->tokens, sep, "?->")) put(e, "cxxe_p");
    else {
        if (first > 0 && tok_is(&e->ir->tokens, first - 1, "?->")) put(e, "cxxe_p->");
        emit_range(e, first, sep - 1);
    }
    put(e, ", ");
    emit_range(e, open + 1, close - 1);
    put(e, e->registry ? "))" : ")");
}
