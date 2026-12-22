/*
 * Sema/TypeLookup.c
 *
 * Light type inference (see TypeLookup.h).
 */

#include "Core/Common.h"
#include "Sema/TypeLookup.h"
#include "Core/Memory.h"
#include "Lexer/TokenNav.h"

#define MAX_INFERENCE_DEPTH 12

static int infer(const IR *ir, size_t a, size_t b, TypeRef *out, int depth);

void type_ref_free(TypeRef *t) {
    str_free(&t->text);
    free(t->scope);
    t->scope = NULL;
}

static void type_ref_init(TypeRef *t) {
    str_init(&t->text);
    t->scope = NULL;
}

static int type_ref_set(TypeRef *t, const char *text, size_t n, const char *scope) {
    char *s = xstrdup0(scope); /* scope may point into *t */
    char *copy = xstrndup0(text, n);
    type_ref_free(t);
    t->scope = s;
    str_put(&t->text, copy);
    free(copy);
    str_trim_ascii(&t->text);
    return t->text.len > 0;
}

/* ------------------------------------------------------------------------- */
/* Scopes and classes                                                         */
/* ------------------------------------------------------------------------- */

int is_class_kind(NodeKind k) { return k == N_CLASS || k == N_STRUCT || k == N_UNION; }

static int is_function_kind(NodeKind k) {
    return k == N_FUNCTION || k == N_METHOD || k == N_CONSTRUCTOR || k == N_DESTRUCTOR || k == N_OPERATOR_FUNCTION;
}

int64_t enclosing_body(const IR *ir, size_t tok) {
    return tok < ir->tokens.n ? ir_index(ir)->body_of[tok] : -1;
}

/* "A::B::c" -> "A::B" (empty for an unqualified name). */
static char *parent_scope(const char *qualified) {
    const char *last = NULL, *p;
    for (p = qualified ? qualified : ""; *p; ++p) if (p[0] == ':' && p[1] == ':') last = p;
    return last ? xstrndup0(qualified, (size_t)(last - qualified)) : xstrdup0("");
}

/* By nesting, or by the qualified name for a method defined out of its
   class. */
int64_t owner_class(const IR *ir, int64_t node) {
    int64_t p, cls;
    char *scope;
    if (node < 0) return -1;
    for (p = ir->nodes[node].parent; p >= 0; p = ir->nodes[p].parent) {
        if (is_class_kind(ir->nodes[p].kind)) return p;
        if (is_function_kind(ir->nodes[p].kind)) break;
    }
    scope = parent_scope(ir->nodes[node].qualified);
    cls = *scope ? find_class(ir, scope, "") : -1;
    free(scope);
    return cls;
}

/* `a::b::c` ends with `b::c` on a `::` boundary. */
static int has_scope_suffix(const char *full, const char *suffix) {
    size_t fl = strlen(full), sl = strlen(suffix);
    if (sl > fl || strcmp(full + fl - sl, suffix) != 0) return 0;
    return sl == fl || full[fl - sl - 1] == ':';
}

/* Reduces a type to the name of its class: "const ns::Box<int>&" -> "ns::Box".
   Pointers are kept out: the caller knows whether it dereferences. */
static char *class_name_of_type(const char *t) {
    static const char *const skip[] = { "const", "volatile", "typename", "class", "struct", "union", "static", "constexpr",
        "inline", "mutable", "thread_local", "extern", "constinit", "typedef", NULL };
    Str o;
    int depth = 0;
    str_init(&o);
    while (*t) {
        if (*t == '<') depth++;
        else if (*t == '>') { if (depth) depth--; }
        else if (!depth && (isalpha((unsigned char)*t) || *t == '_')) {
            const char *w = t;
            size_t n, k;
            while (isalnum((unsigned char)*t) || *t == '_') t++;
            n = (size_t)(t - w);
            for (k = 0; skip[k]; ++k) if (strlen(skip[k]) == n && !strncmp(skip[k], w, n)) break;
            if (!skip[k]) str_putn(&o, w, n);
            continue;
        } else if (!depth && t[0] == ':' && t[1] == ':') { if (o.len) str_put(&o, "::"); t++; }
        t++;
    }
    return str_take(&o);
}

/* Follows aliases (using, typedef), whose chain could be infinite in invalid
   code: `depth` stops it. */
static int64_t find_class_depth(const IR *ir, const char *name, const char *scope, int depth) {
    const IRIndex *index = ir_index(ir);
    char *prefix, *bare = class_name_of_type(name);
    int64_t found = -1;
    size_t i;
    if (!*bare || depth > MAX_INFERENCE_DEPTH) { free(bare); return -1; }
    /* Innermost scope outward: A::B::Name, A::Name, Name. */
    prefix = xstrdup0(scope);
    for (;;) {
        int matches = 0;
        Str q;
        str_init(&q);
        if (*prefix) { str_put(&q, prefix); str_put(&q, "::"); }
        str_put(&q, bare);
        for (i = 0; i < index->type_n; ++i) {
            const IRNode *n = &ir->nodes[index->types[i]];
            if (!n->qualified || strcmp(n->qualified, q.data)) continue;
            if (is_class_kind(n->kind) && !(n->flags & NF_FORWARD_DECL)) { found = index->types[i]; matches++; }
            else if ((n->kind == N_USING_DECL || n->kind == N_TYPEDEF) && n->type && *n->type && strcmp(n->type, name)) {
                /* alias */
                char *alias_scope = parent_scope(n->qualified);
                found = find_class_depth(ir, n->type, alias_scope, depth + 1);
                free(alias_scope);
                matches = found >= 0 ? matches + 1 : 2;
            }
        }
        str_free(&q);
        if (matches || !*prefix) {
            if (matches > 1) found = -1; /* specialisations: only C++ can choose */
            if (matches) { free(prefix); free(bare); return found; }
            break;
        }
        { char *up = parent_scope(prefix); free(prefix); prefix = up; }
    }
    free(prefix);
    /* Reached through a using-declaration or a nested scope we did not track:
       accept a unique suffix match. */
    {
        int matches = 0;
        for (i = 0; i < index->type_n; ++i) {
            const IRNode *n = &ir->nodes[index->types[i]];
            if (!is_class_kind(n->kind) || (n->flags & NF_FORWARD_DECL) || !n->qualified || !has_scope_suffix(n->qualified, bare)) continue;
            found = index->types[i];
            matches++;
        }
        if (matches != 1) found = -1;
    }
    free(bare);
    return found;
}

int64_t find_class(const IR *ir, const char *name, const char *scope) {
    return find_class_depth(ir, name, scope ? scope : "", 0);
}

/* The bases are kept as text in node.type: "public A, private B<int>". */
int next_base_class(const IR *ir, int64_t cls, size_t *next, int64_t *out) {
    const char *t = ir->nodes[cls].type ? ir->nodes[cls].type : "";
    size_t i = *next, start, n = strlen(t);
    int depth = 0;
    char *part, *name = NULL, *scope;
    while (i < n && (isspace((unsigned char)t[i]) || t[i] == ',')) i++;
    if (i >= n) return 0;
    start = i;
    for (; i < n; ++i) {
        if (t[i] == '<' || t[i] == '(') depth++;
        else if (t[i] == '>' || t[i] == ')') depth--;
        else if (t[i] == ',' && depth <= 0) break;
    }
    part = xstrndup0(t + start, i - start);
    /* drop the access specifier and virtual */
    {
        const char *w = part;
        for (;;) {
            static const char *const words[] = { "public", "protected", "private", "virtual", NULL };
            size_t k;
            while (isspace((unsigned char)*w)) w++;
            for (k = 0; words[k]; ++k) {
                size_t l = strlen(words[k]);
                if (!strncmp(w, words[k], l) && isspace((unsigned char)w[l])) { w += l; break; }
            }
            if (!words[k]) break;
        }
        name = xstrdup0(w);
    }
    scope = parent_scope(ir->nodes[cls].qualified);
    *out = find_class(ir, name, scope);
    if (*out == cls) *out = -1;
    free(scope);
    free(name);
    free(part);
    *next = i;
    return 1;
}

/* ------------------------------------------------------------------------- */
/* Types of members                                                           */
/* ------------------------------------------------------------------------- */

/* Return type without specifiers such as static or inline; for
   `auto f() -> T` the trailing type is not recorded: unknown. */
static int is_deduced(const char *type) {
    char *bare = class_name_of_type(type);
    int r = strcmp(bare, "auto") == 0 || strcmp(bare, "decltype") == 0 || !*bare;
    free(bare);
    return r;
}

/* Type of member `name` (called when is_call) of class cls or of its bases. */
static int member_type(const IR *ir, int64_t cls, const char *name, int is_call, TypeRef *out, int depth) {
    int64_t c, base;
    size_t next = 0;
    const char *found = NULL;
    if (depth > MAX_INFERENCE_DEPTH) return 0;
    for (c = ir->nodes[cls].first_child; c >= 0; c = ir->nodes[c].next_sibling) {
        const IRNode *m = &ir->nodes[c];
        const char *type = NULL;
        if (!m->name || strcmp(m->name, name)) continue;
        if (!is_call && (m->kind == N_FIELD_DECL || (m->kind == N_PROPERTY && (m->flags & NF_PROPERTY_COMPUTED)))) {
            if (m->flags & NF_ARRAY) {
                Str t;
                str_init(&t);
                str_put(&t, m->type);
                str_put(&t, "*");
                type_ref_set(out, t.data, t.len, ir->nodes[cls].qualified);
                str_free(&t);
                return 1;
            }
            type = m->type;
        } else if (is_call && m->kind == N_METHOD) type = m->return_type;
        if (!type || !*type) continue;
        if (found && strcmp(found, type)) return 0; /* overloads with different results */
        found = type;
    }
    if (found) return !is_deduced(found) && type_ref_set(out, found, strlen(found), ir->nodes[cls].qualified);
    while (next_base_class(ir, cls, &next, &base))
        if (base >= 0 && member_type(ir, base, name, is_call, out, depth + 1)) return 1;
    return 0;
}

/* ------------------------------------------------------------------------- */
/* Derived types                                                              */
/* ------------------------------------------------------------------------- */

/* Removes trailing references and const: "T* const&" -> "T*". */
static void strip_reference(TypeRef *t) {
    for (;;) {
        str_trim_ascii(&t->text);
        if (t->text.len && t->text.data[t->text.len - 1] == '&') t->text.data[--t->text.len] = 0;
        else if (t->text.len > 5 && !strcmp(t->text.data + t->text.len - 5, "const")) t->text.data[t->text.len -= 5] = 0;
        else return;
    }
}

static int is_pointer(TypeRef *t) {
    strip_reference(t);
    return t->text.len && t->text.data[t->text.len - 1] == '*';
}

/* Replaces t by its index-th template argument. */
static int template_argument(TypeRef *t, int index) {
    const char *p = strchr(t->text.data, '<'), *start;
    int depth = 0;
    if (!p) return 0;
    for (start = ++p; *p; ++p) {
        if (*p == '<' || *p == '(') depth++;
        else if ((*p == '>' || *p == ')') && depth) depth--;
        else if (*p == ',' && !depth) { if (index-- == 0) break; start = p + 1; }
        else if (*p == '>') break;
    }
    if (index > 0) return 0;
    return type_ref_set(t, start, (size_t)(p - start), t->scope);
}

static int is_one_of(const char *name, const char *const *set) {
    for (; *set; ++set) if (has_scope_suffix(name, *set)) return 1;
    return 0;
}

static const char *const smart_pointers[] = { "unique_ptr", "shared_ptr", "optional", NULL };
static const char *const sequences[] = { "vector", "array", "deque", "list", "span", "initializer_list", "set", "unordered_set", "forward_list", NULL };
static const char *const maps[] = { "map", "unordered_map", NULL };

/* *t */
static int dereference(TypeRef *t) {
    char *name;
    int ok;
    if (is_pointer(t)) { t->text.data[--t->text.len] = 0; str_trim_ascii(&t->text); return 1; }
    name = class_name_of_type(t->text.data);
    ok = is_one_of(name, smart_pointers) && template_argument(t, 0);
    free(name);
    return ok;
}

/* t[i], or the element visited by a range-for. */
static int element_type(TypeRef *t) {
    char *name;
    int ok;
    if (is_pointer(t)) return dereference(t);
    name = class_name_of_type(t->text.data);
    ok = is_one_of(name, sequences) && template_argument(t, 0);
    free(name);
    return ok;
}

/* The value for a map, the element for a sequence. */
static int subscript_type(TypeRef *t) {
    char *name;
    int ok;
    strip_reference(t);
    name = class_name_of_type(t->text.data);
    ok = is_one_of(name, maps) && template_argument(t, 1);
    free(name);
    return ok || element_type(t);
}

/* ------------------------------------------------------------------------- */
/* Local declarations                                                         */
/* ------------------------------------------------------------------------- */

size_t type_end(const TokenVec *tv, size_t s, size_t limit) {
    static const char *const cv[] = { "const", "volatile", "static", "constexpr", "thread_local", "mutable", "inline", "extern",
        "typename", "struct", "class", "union", "enum", "register", "constinit", NULL };
    static const char *const builtin[] = { "int", "char", "bool", "float", "double", "long", "short", "unsigned", "signed",
        "auto", "void", "wchar_t", "char8_t", "char16_t", "char32_t", NULL };
    size_t i = s;
    int named = 0;
    for (; i <= limit; ) {
        if (tok_is_any(tv, i, cv)) { i++; continue; }
        if (tok_is_any(tv, i, builtin)) { named = 1; i++; continue; }
        if (!named && (tok_is_ident(tv, i) || tok_is(tv, i, "::"))) {
            if (tok_is(tv, i, "::")) i++;
            for (;;) {
                size_t m;
                if (!tok_is_ident(tv, i)) return TOK_NONE;
                i++;
                m = tok_is(tv, i, "<") ? tok_template_close(tv, i, limit) : TOK_NONE;
                if (m != TOK_NONE) i = m + 1;
                if (!tok_is(tv, i, "::")) break;
                i++;
            }
            named = 1;
            continue;
        }
        break;
    }
    if (!named) return TOK_NONE;
    while (tok_is(tv, i, "*") || tok_is(tv, i, "&") || tok_is(tv, i, "&&") || tok_is(tv, i, "const") || tok_is(tv, i, "...")) i++;
    return i;
}

/* Declaration of `name` in the statement starting at s. `end` limits the
   search (the use position). */
static int declaration_at(const IR *ir, size_t s, size_t end, const char *name, TypeRef *out, int depth, int *found) {
    const TokenVec *tv = &ir->tokens;
    size_t after = type_end(tv, s, end), i, decl_end = after;
    int64_t body;
    char *scope;
    int ok = 0;
    if (after == TOK_NONE || !tok_is_ident(tv, after)) return 0;
    /* first declarator, then the ones after each comma */
    i = after;
    for (;;) {
        size_t next;
        if (tok_is(tv, i, name)) break;
        next = i + 1;
        while (next < tv->n && next <= end && !tok_is(tv, next, ",")) {
            if (tok_is(tv, next, ";") || tok_is(tv, next, ")") || tok_is(tv, next, ":")) return 0;
            if (tok_is(tv, next, "(") || tok_is(tv, next, "{") || tok_is(tv, next, "[")) {
                size_t m = tok_match(tv, next);
                if (m == TOK_NONE) return 0;
                next = m;
            }
            next++;
        }
        if (!tok_is(tv, next, ",") || next > end) return 0;
        i = next + 1;
        while (tok_is(tv, i, "*") || tok_is(tv, i, "&")) i++;
        if (!tok_is_ident(tv, i)) return 0;
    }
    /* `name` must be followed by something that ends a declarator. */
    {
        static const char *const ends[] = { "=", ";", "{", "(", ",", ":", ")", "[", NULL };
        if (!tok_is_any(tv, i + 1, ends)) return 0;
    }
    *found = 1;
    body = enclosing_body(ir, s);
    scope = xstrdup0(body >= 0 && ir->nodes[body].qualified ? ir->nodes[body].qualified : "");
    {
        size_t from = (size_t)tv->v[s].byte_start, to = (size_t)tv->v[decl_end - 1].byte_end;
        type_ref_set(out, (const char *)ir->source + from, to - from, scope);
    }
    if (is_deduced(out->text.data)) {
        TypeRef init;
        type_ref_init(&init);
        if (tok_is(tv, i + 1, "=")) ok = infer(ir, i + 2, tok_expr_end(tv, i + 2, tv->n - 1), &init, depth + 1);
        else if (tok_is(tv, i + 1, ":")) { /* range-for: element of the range */
            size_t close = i + 2;
            while (close < tv->n && !tok_is(tv, close, ")")) {
                if (tok_is(tv, close, "(") || tok_is(tv, close, "{") || tok_is(tv, close, "[")) {
                    size_t m = tok_match(tv, close);
                    if (m == TOK_NONE) break;
                    close = m;
                }
                close++;
            }
            ok = infer(ir, i + 2, close - 1, &init, depth + 1);
            if (ok) ok = element_type(&init);
        }
        type_ref_free(out);
        if (ok) { *out = init; }
        else type_ref_free(&init);
        free(scope);
        return ok;
    }
    if (tok_is(tv, i + 1, "[")) str_put(&out->text, "*");
    free(scope);
    return out->text.len > 0;
}

/* Walks back from tok over the statements of the enclosing blocks. Blocks that
   are already closed are skipped, so the declaration found is the visible,
   innermost one. */
static int local_declaration(const IR *ir, size_t tok, size_t body_open, const char *name, TypeRef *out, int depth, int *found) {
    const TokenVec *tv = &ir->tokens;
    size_t i = tok;
    int at_header = 1; /* no `;` or `}` since the block (or statement) began: a `)` closes its header */
    while (i > body_open) {
        size_t m;
        --i;
        if (tok_is(tv, i, "}") || tok_is(tv, i, ")") || tok_is(tv, i, "]")) {
            m = tok_match(tv, i);
            if (m == TOK_NONE || m < body_open) continue;
            if (tok_is(tv, i, ")") && at_header) {
                /* for (T x : ...), if (T x = ...; ...), catch (T x), lambda (T x) */
                size_t next = m + 1, s, e;
                while (next < i) {
                    int ok = declaration_at(ir, next, i, name, out, depth, found);
                    if (*found) return ok;
                    if (!tok_next_item(tv, &next, i - 1, 0, &s, &e)) break;
                }
                for (s = m + 1; s < i; ++s)
                    if (tok_is(tv, s, ";")) {
                        int ok = declaration_at(ir, s + 1, i, name, out, depth, found);
                        if (*found) return ok;
                    }
            }
            if (tok_is(tv, i, "}") && !tok_is(tv, i + 1, ",") && !tok_is(tv, i + 1, ")") && !tok_is(tv, i + 1, ";") && !tok_is(tv, i + 1, ".")) at_header = 0;
            i = m;
            if (tok_is(tv, i, "{") && !at_header) {
                int ok = declaration_at(ir, (size_t)tv->v[i].match + 1, tok, name, out, depth, found);
                if (*found) return ok;
            }
            continue;
        }
        if (tok_is(tv, i, ";") || tok_is(tv, i, "{") || (tok_is(tv, i, ":") && !tok_is(tv, i - 1, ")")) ||
            (tok_is(tv, i, "(") && tok_is_word(tv, i - 1) && !tok_is_ident(tv, i - 1))) { /* for (T x = ...; <here> */
            int ok = declaration_at(ir, i + 1, tok, name, out, depth, found);
            if (*found) return ok;
            at_header = tok_is(tv, i, "{");
        }
    }
    return 0;
}

/* In the order of C++: local variables, parameters, members, global
   variables. *found: the variable exists, even if its type is unknown. */
static int variable_type(const IR *ir, size_t tok, const char *name, TypeRef *out, int depth, int *found) {
    int64_t body = enclosing_body(ir, tok), c, cls;
    size_t i;
    if (body >= 0) {
        const IRNode *fn = &ir->nodes[body];
        if (fn->tok_b != UINT64_MAX && tok > fn->tok_b) {
            int ok = local_declaration(ir, tok, (size_t)fn->tok_b, name, out, depth, found);
            if (*found) return ok;
        }
        for (c = fn->first_child; c >= 0; c = ir->nodes[c].next_sibling) {
            const IRNode *p = &ir->nodes[c];
            if (p->kind != N_PARAM_DECL || !p->name || strcmp(p->name, name)) continue;
            *found = 1;
            if (is_deduced(p->type)) return 0;
            if (p->flags & NF_ARRAY) {
                type_ref_set(out, p->type, strlen(p->type), fn->qualified);
                str_put(&out->text, "*");
                return 1;
            }
            return type_ref_set(out, p->type, strlen(p->type), fn->qualified);
        }
        cls = owner_class(ir, body);
        if (cls >= 0 && member_type(ir, cls, name, 0, out, 0)) { *found = 1; return 1; }
    }
    for (i = 0; i < ir->node_count; ++i) {
        const IRNode *n = &ir->nodes[i];
        if (n->kind != N_VAR_DECL || !n->name || strcmp(n->name, name) || !n->type || is_deduced(n->type)) continue;
        *found = 1;
        {
            char *scope = parent_scope(n->qualified);
            int ok = type_ref_set(out, n->type, strlen(n->type), scope);
            free(scope);
            if (ok && (n->flags & NF_ARRAY)) str_put(&out->text, "*");
            return ok;
        }
    }
    return 0;
}

int variable_is_visible(const IR *ir, size_t tok, const char *name) {
    TypeRef t;
    int found = 0;
    type_ref_init(&t);
    variable_type(ir, tok, name, &t, 0, &found);
    type_ref_free(&t);
    if (!found) { /* fields without a usable type, e.g. deduced ones */
        int64_t cls = owner_class(ir, enclosing_body(ir, tok)), c;
        if (cls >= 0)
            for (c = ir->nodes[cls].first_child; c >= 0; c = ir->nodes[c].next_sibling)
                if (ir->nodes[c].kind == N_FIELD_DECL && ir->nodes[c].name && !strcmp(ir->nodes[c].name, name)) found = 1;
    }
    return found;
}

/* ------------------------------------------------------------------------- */
/* Expressions                                                                */
/* ------------------------------------------------------------------------- */

/* Return type of a function, when all its visible overloads agree. */
static int function_result(const IR *ir, const char *qname, TypeRef *out) {
    const IRIndex *index = ir_index(ir);
    size_t i;
    const IRNode *found = NULL;
    for (i = 0; i < index->callable_n; ++i) {
        const IRNode *n = &ir->nodes[index->callables[i]];
        if ((n->kind != N_FUNCTION && n->kind != N_METHOD) || !n->qualified || !n->return_type || !has_scope_suffix(n->qualified, qname)) continue;
        if (found && strcmp(found->return_type, n->return_type)) return 0;
        found = n;
    }
    if (!found || is_deduced(found->return_type)) return 0;
    {
        char *scope = parent_scope(found->qualified);
        int ok = type_ref_set(out, found->return_type, strlen(found->return_type), scope);
        free(scope);
        return ok;
    }
}

/* Source text of tokens a..b. */
static char *source_text(const IR *ir, size_t a, size_t b) {
    size_t from = (size_t)ir->tokens.v[a].byte_start, to = (size_t)ir->tokens.v[b].byte_end;
    return xstrndup0((const char *)ir->source + from, to - from);
}

/* Name followed by its suffixes. *pos is left on the last token consumed. */
static int infer_name(const IR *ir, size_t a, size_t b, size_t *pos, TypeRef *out, int depth) {
    const TokenVec *tv = &ir->tokens;
    size_t last = a, lt = TOK_NONE, targs_open = TOK_NONE;
    int64_t body = enclosing_body(ir, a);
    const char *scope = body >= 0 && ir->nodes[body].qualified ? ir->nodes[body].qualified : "";
    char *name;
    int ok = 0, found = 0;
    for (;;) {
        lt = tok_is(tv, last + 1, "<") ? tok_template_close(tv, last + 1, b) : TOK_NONE;
        if (lt != TOK_NONE) { targs_open = last + 1; last = lt; }
        if (tok_is(tv, last + 1, "::") && last + 2 <= b) { last += 2; continue; }
        break;
    }
    if (last == a && !(tok_is(tv, a + 1, "(") || tok_is(tv, a + 1, "{"))) {
        *pos = a;
        return variable_type(ir, a, tok_text(tv, a), out, depth, &found);
    }
    name = source_text(ir, a, targs_open == TOK_NONE ? last : targs_open - 1);
    if (tok_is(tv, last + 1, "(") || tok_is(tv, last + 1, "{")) {
        size_t open = last + 1, close = tok_match(tv, open);
        if (close == TOK_NONE || close > b) { free(name); return 0; }
        *pos = close;
        if (targs_open != TOK_NONE && (!strcmp(name, "std::make_unique") || !strcmp(name, "std::make_shared"))) {
            char *arg = source_text(ir, targs_open + 1, last - 1);
            Str t;
            str_init(&t);
            str_put(&t, !strcmp(name, "std::make_unique") ? "std::unique_ptr<" : "std::shared_ptr<");
            str_put(&t, arg);
            str_ch(&t, '>');
            ok = type_ref_set(out, t.data, t.len, scope);
            str_free(&t);
            free(arg);
        } else if ((!strcmp(name, "std::move") || !strcmp(name, "std::ref") || !strcmp(name, "std::as_const")) && close > open + 1)
            ok = infer(ir, open + 1, close - 1, out, depth + 1);
        else if (find_class(ir, name, scope) >= 0) {
            char *full = source_text(ir, a, last);
            ok = type_ref_set(out, full, strlen(full), scope);
            free(full);
        } else {
            int64_t cls = body >= 0 ? owner_class(ir, body) : -1;
            ok = (cls >= 0 && last == a && member_type(ir, cls, name, 1, out, 0)) || function_result(ir, name, out);
        }
    }
    free(name);
    return ok;
}

/* .member or .member(...) applied to the object type in *out. */
static int infer_member(const IR *ir, size_t member, size_t b, size_t *pos, TypeRef *out, int arrow) {
    const TokenVec *tv = &ir->tokens;
    const char *name = tok_text(tv, member);
    int is_call = tok_is(tv, member + 1, "(") && member + 1 <= b;
    int64_t cls;
    *pos = is_call ? tok_match(tv, member + 1) : member;
    if (*pos == TOK_NONE || *pos > b) return 0;
    if (arrow && !dereference(out)) return 0;
    strip_reference(out);
    if (is_pointer(out)) return 0;
    cls = find_class(ir, out->text.data, out->scope);
    if (cls >= 0) return member_type(ir, cls, name, is_call, out, 0);
    if (is_call) {
        static const char *const element[] = { "at", "front", "back", NULL };
        size_t k;
        if (!strcmp(name, "get") && dereference(out)) { str_put(&out->text, "*"); return 1; }
        if (!strcmp(name, "value")) return dereference(out);
        for (k = 0; element[k]; ++k) if (!strcmp(name, element[k])) return subscript_type(out);
        return 0;
    }
    if (!strcmp(name, "first")) return template_argument(out, 0);
    if (!strcmp(name, "second")) return template_argument(out, 1);
    return 0;
}

/* Type of a primary expression, then of each suffix applied to it: `.x`,
   `->f()`, `[i]`. Returns 0 as soon as something is unknown. */
static int infer(const IR *ir, size_t a, size_t b, TypeRef *out, int depth) {
    const TokenVec *tv = &ir->tokens;
    size_t pos;
    int64_t body = enclosing_body(ir, a);
    const char *scope = body >= 0 && ir->nodes[body].qualified ? ir->nodes[body].qualified : "";
    if (a > b || b >= tv->n || depth > MAX_INFERENCE_DEPTH) return 0;
    if (tok_is(tv, a, "*")) return infer(ir, a + 1, b, out, depth + 1) && dereference(out);
    if (tok_is(tv, a, "&")) {
        if (!infer(ir, a + 1, b, out, depth + 1)) return 0;
        strip_reference(out);
        str_put(&out->text, "*");
        return 1;
    }
    if (tok_is(tv, a, "new")) {
        size_t after = type_end(tv, a + 1, b + 1);
        char *t;
        if (after == TOK_NONE) return 0;
        t = source_text(ir, a + 1, after - 1);
        type_ref_set(out, t, strlen(t), scope);
        str_ch(&out->text, '*');
        free(t);
        return 1;
    }
    if (tok_is(tv, a, "(")) {
        pos = tok_match(tv, a);
        if (pos == TOK_NONE || pos > b || pos == a + 1 || !infer(ir, a + 1, pos - 1, out, depth + 1)) return 0;
        if (pos < b && !tok_is(tv, pos + 1, ".") && !tok_is(tv, pos + 1, "->") && !tok_is(tv, pos + 1, "[")) return 0;
    } else if (tok_is(tv, a, "this")) {
        int64_t cls = body >= 0 ? owner_class(ir, body) : -1;
        if (cls < 0 || !ir->nodes[cls].qualified) return 0;
        type_ref_set(out, ir->nodes[cls].qualified, strlen(ir->nodes[cls].qualified), "");
        str_ch(&out->text, '*');
        pos = a;
    } else if (tok_is(tv, a, "static_cast") || tok_is(tv, a, "dynamic_cast") || tok_is(tv, a, "const_cast") || tok_is(tv, a, "reinterpret_cast")) {
        size_t lt = tok_template_close(tv, a + 1, b);
        char *t;
        if (lt == TOK_NONE || !tok_is(tv, lt + 1, "(")) return 0;
        t = source_text(ir, a + 2, lt - 1);
        type_ref_set(out, t, strlen(t), scope);
        free(t);
        pos = tok_match(tv, lt + 1);
        if (pos == TOK_NONE || pos > b) return 0;
    } else if (tok_is_ident(tv, a) || tok_is(tv, a, "::")) {
        if (!infer_name(ir, a, b, &pos, out, depth)) return 0;
    } else return 0;

    while (pos < b) {
        size_t next = pos + 1;
        if (tok_is(tv, next, "[")) {
            pos = tok_match(tv, next);
            if (pos == TOK_NONE || pos > b || !subscript_type(out)) return 0;
        } else if ((tok_is(tv, next, ".") || tok_is(tv, next, "->") || tok_is(tv, next, "?->")) && next < b) {
            if (!infer_member(ir, next + 1, b, &pos, out, !tok_is(tv, next, "."))) return 0;
        } else return 0;
    }
    return out->text.len > 0;
}

int expr_type(const IR *ir, size_t a, size_t b, TypeRef *out) {
    int ok;
    type_ref_init(out);
    ok = infer(ir, a, b, out, 0);
    if (!ok) type_ref_free(out);
    return ok;
}

/* A `->` on a pointer or smart pointer gives the class it points to. */
int64_t receiver_class_of(const IR *ir, size_t a, size_t sep) {
    TypeRef t;
    int64_t cls = -1;
    if (sep == 0 || a >= sep || !expr_type(ir, a, sep - 1, &t)) return -1;
    if (tok_is(&ir->tokens, sep, ".") ? !is_pointer(&t) : dereference(&t)) {
        strip_reference(&t);
        if (!is_pointer(&t)) cls = find_class(ir, t.text.data, t.scope);
    }
    type_ref_free(&t);
    return cls;
}
