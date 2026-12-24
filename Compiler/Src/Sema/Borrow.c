/*
 * Sema/Borrow.c
 *
 * Moves and borrows of the local variables of safe code (see Safety.h).
 *
 * The body of each function is walked once in execution order with a State:
 * for each variable, can it be used, and which loans are active. A loan says
 * that a variable (the holder: reference, pointer, view, iterator, lambda)
 * refers to another one (the owner). It breaks when the owner is moved,
 * destroyed, or modified in a way that may free what is referred to. The error
 * is reported when a holder with a broken loan is used, never before: like in
 * Rust, a borrow lasts until its last use.
 *
 * Branches are walked separately from the same state, then merged: a variable
 * moved in one of them may be moved afterwards. Loops are walked twice, so that
 * the second turn sees the effects of the first.
 *
 * What is not tracked: members of objects, and what other functions do with
 * their arguments.
 */

#include "Core/Common.h"
#include "Sema/Safety.h"
#include "Core/Memory.h"
#include "Core/StrBuf.h"
#include "Lexer/TokenNav.h"
#include "Sema/MatchArms.h"
#include "Sema/Resolve.h"
#include "Sema/TypeLookup.h"

typedef enum { VALUE, REFERENCE, POINTER, VIEW, CLOSURE } VarKind;
typedef enum { USABLE, MOVED, BROKEN } VarStatus;
typedef enum { BY_CHANGE, BY_MOVE, BY_END } Cause;

typedef struct {
    const char *name;
    size_t declared;   /* token, identifies the variable */
    VarKind kind;
    int visible;
    int outer;         /* lives longer than the function: reference parameter, member... */
    int is_static;
    int copied;        /* number: moving it copies it */
    int unknown_type;  /* auto */
    int own;
    int rvalue;        /* T&& parameter: the caller owns the object */
} Var;

typedef struct {
    size_t holder, owner; /* variables */
    char *path;           /* part of the owner: "" all of it, ".items" a member,
                             ".items[]" something in the memory it manages */
    size_t token;
} Loan;

typedef struct {
    uint8_t status, cause;
    size_t where;    /* token that moved it or broke the loan */
    size_t culprit;  /* owner of the broken loan */
} VarState;

typedef struct {
    VarState *vars;
    uint8_t *loans;  /* active? */
    size_t var_n, loan_n;
    int dead;        /* this point cannot be reached */
} State;

typedef struct { Loan *v; size_t n; } LoanList;

typedef struct {
    size_t path_var;
    const char *path;
    size_t token;
} Change;

typedef struct {
    const IR *ir;
    const TokenVec *tv;
    const IRNode *fn;
    Var *vars;
    size_t var_n;
    Loan *loans;
    size_t loan_n;
    State now;
    State *breaks, *continues, *entry; /* of the innermost loop or switch; entry: state at its cases */
    int in_lambda;
    const uint8_t *own; /* set outside of safe code: only these variables matter */
} Walk;

static size_t walk_statement(Walk *w, size_t i, size_t last);
static void walk_statements(Walk *w, size_t a, size_t b);
static void walk_expression(Walk *w, size_t a, size_t b);

/* ------------------------------------------------------------------------- */
/* States                                                                     */
/* ------------------------------------------------------------------------- */

/* Variables and loans are discovered along the way: the states grow with
   them. The new entries are zero: usable, inactive. */
static void state_reserve(State *s, size_t vars, size_t loans) {
    if (vars > s->var_n) {
        s->vars = (VarState *)xrealloc(s->vars, vars * sizeof(*s->vars));
        memset(s->vars + s->var_n, 0, (vars - s->var_n) * sizeof(*s->vars));
        s->var_n = vars;
    }
    if (loans > s->loan_n) {
        s->loans = (uint8_t *)xrealloc(s->loans, loans);
        memset(s->loans + s->loan_n, 0, loans - s->loan_n);
        s->loan_n = loans;
    }
}

static State state_copy(const State *s) {
    State c;
    memset(&c, 0, sizeof(c));
    state_reserve(&c, s->var_n, s->loan_n);
    if (s->var_n) memcpy(c.vars, s->vars, s->var_n * sizeof(*s->vars));
    if (s->loan_n) memcpy(c.loans, s->loans, s->loan_n);
    c.dead = s->dead;
    return c;
}

static void state_free(State *s) {
    free(s->vars);
    free(s->loans);
    memset(s, 0, sizeof(*s));
}

static void state_set(State *s, State value) {
    state_free(s);
    *s = value;
}

/* State of a point that cannot be reached: merging it changes nothing. */
static State state_dead(void) {
    State s;
    memset(&s, 0, sizeof(s));
    s.dead = 1;
    return s;
}

/* s: what may be true after s or after other. */
static void state_merge(State *s, const State *other) {
    size_t i;
    if (other->dead) return;
    if (s->dead) { state_set(s, state_copy(other)); return; }
    state_reserve(s, other->var_n, other->loan_n);
    for (i = 0; i < other->var_n; ++i) if (s->vars[i].status == USABLE && other->vars[i].status != USABLE) s->vars[i] = other->vars[i];
    for (i = 0; i < other->loan_n; ++i) s->loans[i] |= other->loans[i];
}

/* ------------------------------------------------------------------------- */
/* Variables and loans                                                        */
/* ------------------------------------------------------------------------- */

static size_t find_var(const Walk *w, const char *name) {
    size_t i;
    for (i = w->var_n; i-- > 0;) if (w->vars[i].visible && !strcmp(w->vars[i].name, name)) return i;
    return TOK_NONE;
}

/* Adds a variable, or brings back the same one when a loop is walked again:
   it is identified by its token. */
static size_t declare(Walk *w, const char *name, size_t token, VarKind kind) {
    size_t i;
    Var *v;
    for (i = 0; i < w->var_n && w->vars[i].declared != token; ++i) {}
    if (i == w->var_n) {
        w->vars = (Var *)xrealloc(w->vars, (w->var_n + 1) * sizeof(*w->vars));
        w->var_n++;
    }
    v = &w->vars[i];
    memset(v, 0, sizeof(*v));
    v->name = name;
    v->declared = token;
    v->kind = kind;
    v->visible = 1;
    v->own = w->own && w->own[token];
    state_reserve(&w->now, w->var_n, w->loan_n);
    memset(&w->now.vars[i], 0, sizeof(w->now.vars[i]));
    for (token = 0; token < w->loan_n; ++token) if (w->loans[token].holder == i) w->now.loans[token] = 0;
    return i;
}

/* Name followed as a variable at i: not a member, function or namespace. */
static int is_variable_use(const Walk *w, size_t i) {
    const TokenVec *tv = w->tv;
    return tok_is_ident(tv, i) && !(i > 0 && (tok_is(tv, i - 1, ".") || tok_is(tv, i - 1, "->") || tok_is(tv, i - 1, "::") || tok_is(tv, i - 1, "?->"))) &&
           !tok_is(tv, i + 1, "::");
}

/* Variable used at i, TOK_NONE when it is not a tracked one. */
static size_t var_at(const Walk *w, size_t i) {
    return is_variable_use(w, i) ? find_var(w, tok_text(w->tv, i)) : TOK_NONE;
}

/* Activates the loan, after creating it if it was not met before. */
static void add_loan(Walk *w, size_t holder, const Loan *l) {
    size_t i;
    for (i = 0; i < w->loan_n; ++i) {
        const Loan *o = &w->loans[i];
        if (o->holder == holder && o->owner == l->owner && o->token == l->token && !strcmp(o->path, l->path)) break;
    }
    if (i == w->loan_n) {
        w->loans = (Loan *)xrealloc(w->loans, (w->loan_n + 1) * sizeof(*w->loans));
        w->loans[i] = *l;
        w->loans[i].holder = holder;
        w->loans[i].path = xstrdup0(l->path);
        w->loan_n++;
    }
    state_reserve(&w->now, w->var_n, w->loan_n);
    w->now.loans[i] = 1;
}

static void list_add(LoanList *list, size_t owner, const char *path, const char *more, size_t token) {
    Loan l;
    Str s;
    str_init(&s);
    str_put(&s, path);
    str_put(&s, more);
    memset(&l, 0, sizeof(l));
    l.owner = owner;
    l.path = str_take(&s);
    l.token = token;
    list->v = (Loan *)xrealloc(list->v, (list->n + 1) * sizeof(*list->v));
    list->v[list->n++] = l;
}

static void list_free(LoanList *list) {
    size_t i;
    for (i = 0; i < list->n; ++i) free(list->v[i].path);
    free(list->v);
    list->v = NULL;
    list->n = 0;
}

/* The part `path` of the owner has changed or disappeared: the holders of
   what depends on it cannot be used any more. */
static void break_loans_of(Walk *w, size_t owner, const char *path, Cause cause, size_t token) {
    size_t i, len = strlen(path);
    for (i = 0; i < w->loan_n; ++i) {
        const Loan *l = &w->loans[i];
        VarState *h;
        if (i >= w->now.loan_n || !w->now.loans[i] || l->owner != owner) continue;
        /* a change of v.items concerns v.items[], not v.items nor v.name[] */
        if (strncmp(l->path, path, len) || (l->path[len] && l->path[len] != '.' && l->path[len] != '[')) continue;
        if (cause == BY_CHANGE && !strchr(l->path + len, '[')) continue;
        w->now.loans[i] = 0;
        h = &w->now.vars[l->holder];
        if (h->status != USABLE) continue;
        h->status = BROKEN;
        h->cause = (uint8_t)cause;
        h->where = token;
        h->culprit = owner;
    }
}

static unsigned line_of(const Walk *w, size_t token) { return (unsigned)w->tv->v[token].line; }

/* Reports the use of a variable that was moved, or whose loan is broken. */
static void check_use(Walk *w, size_t var, size_t token) {
    static const char *const how[] = { "modified", "moved", "destroyed at the end of its scope" };
    const VarState *s;
    if (var >= w->now.var_n || w->now.dead) return;
    s = &w->now.vars[var];
    if (w->own && !(s->status == MOVED ? w->vars[var].own : s->status == BROKEN && w->vars[s->culprit].own)) return;
    if (s->status == MOVED) ir_die_at(w->ir, token, "'%s' is used after being moved (line %u)", w->vars[var].name, line_of(w, s->where));
    if (s->status == BROKEN) {
        const char *owner = w->vars[s->culprit].name;
        if (!*w->vars[var].name)
            ir_die_at(w->ir, token, "'%s' is modified while the loop goes through it", owner);
        if (s->cause == BY_END) ir_die_at(w->ir, token, "'%s' refers to '%s', which no longer exists here", w->vars[var].name, owner);
        ir_die_at(w->ir, token, "'%s' may be invalid: it refers to '%s', which was %s on line %u", w->vars[var].name, owner, how[s->cause], line_of(w, s->where));
    }
}

/* ------------------------------------------------------------------------- */
/* What an expression refers to                                               */
/* ------------------------------------------------------------------------- */

/* Methods of the standard library that do not free or move the content of
   their object. Used when cxxe does not know the class. */
static int is_harmless_method(const char *m) {
    static const char *const names[] = { "size", "empty", "length", "capacity", "begin", "end", "cbegin", "cend", "rbegin", "rend", "crbegin", "crend",
        "at", "data", "c_str", "find", "rfind", "find_if", "find_first_of", "find_last_of", "find_first_not_of", "find_last_not_of", "count", "contains",
        "front", "back", "top", "get", "value", "value_or", "has_value", "substr", "str", "compare", "starts_with", "ends_with", "lower_bound",
        "upper_bound", "equal_range", "lock", "unlock", "try_lock", "load", "store", "exchange", "fetch_add", "fetch_sub", "use_count", "expired",
        "first", "last", "subspan", "is", "as", "to", "get_if", "is_number", "is_string", "to_string", "max_size", "bucket_count", "load_factor",
        "subscribe", "good", "eof", "fail", "bad", "seconds", "milliseconds", "native_handle", "test", "any", "all", "none", "read", "write", "wait",
        "notify_one", "notify_all", "index", "type", "what", "time_since_epoch", "copy", "sort", "reverse", "fill", NULL };
    size_t i;
    for (i = 0; names[i]; ++i) if (!strcmp(names[i], m)) return 1;
    return 0;
}

/* v.push_back(&x), widget.set_target(&x): does the object keep the address? */
static int keeps_argument(const char *method) {
    static const char *const prefixes[] = { "push", "emplace", "insert", "assign", "append", "add", "set", "Push", "Insert", "Append", "Add", "Set", "attach",
        "register", "subscribe", "bind", NULL };
    size_t i;
    for (i = 0; prefixes[i]; ++i) if (!strncmp(method, prefixes[i], strlen(prefixes[i]))) return 1;
    return 0;
}

/* Is there `const` between the parameters and the body of the method? */
static int is_const_method(const IR *ir, const IRNode *m) {
    const TokenVec *tv = &ir->tokens;
    size_t i;
    if ((m->flags & NF_EXTERNAL_DECL) || m->tok_a == UINT64_MAX) return 0;
    i = tok_match(tv, (size_t)m->tok_a);
    if (i == TOK_NONE) return 0;
    for (++i; i < tv->n && !tok_is(tv, i, "{") && !tok_is(tv, i, ";"); ++i) if (tok_is(tv, i, "const")) return 1;
    return 0;
}

/* May object.method() free or move what is inside the object? a..sep: object
   and separator. */
static int changes_object(const Walk *w, size_t a, size_t sep, const char *method) {
    int64_t cls = receiver_class_of(w->ir, a, sep), c;
    if (cls < 0) return !is_harmless_method(method);
    for (c = w->ir->nodes[cls].first_child; c >= 0; c = w->ir->nodes[c].next_sibling) {
        const IRNode *m = &w->ir->nodes[c];
        if (m->kind == N_METHOD && m->name && !strcmp(m->name, method)) return !is_const_method(w->ir, m) && !(m->flags & NF_EXTERNAL_DECL);
    }
    return 0;
}

/* A place in memory: variable.member[index]... */
typedef struct {
    size_t var;     /* TOK_NONE: not a tracked variable */
    Str path;       /* as in Loan; a method call counts as "[]" */
    size_t end;     /* last token of the whole postfix expression */
    size_t path_end;/* last token of the path */
    size_t method;  /* name of the first method called, TOK_NONE */
} Place;

/* Does x own what *x and x->y give? A pointer or an iterator does not. */
static int owns_pointee(const Walk *w, size_t x) {
    TypeRef t;
    int owns = 0;
    if (expr_type(w->ir, x, x, &t)) {
        owns = strstr(t.text.data, "unique_ptr<") || strstr(t.text.data, "shared_ptr<") || strstr(t.text.data, "optional<");
        type_ref_free(&t);
    }
    return owns;
}

static const char *path_of(const Place *p) { return p->path.data ? p->path.data : ""; }

/* Reads `v.items[i].name.size()`: variable v, path ".items[].name", method
   size. */
static Place read_place(const Walk *w, size_t a, size_t b) {
    const TokenVec *tv = w->tv;
    Place p;
    size_t i = a;
    memset(&p, 0, sizeof(p));
    str_init(&p.path);
    p.var = TOK_NONE;
    p.method = TOK_NONE;
    while (tok_is(tv, i, "(") && tok_match(tv, i) == b && b > i + 1) { i++; b--; }
    if (tok_is(tv, i, "*") && i < b) {
        size_t s = i + 1;
        while (tok_is(tv, s, "(") || tok_is(tv, s, "*")) s++;
        p.var = var_at(w, s);
        if (p.var != TOK_NONE && w->vars[p.var].kind == VALUE && !owns_pointee(w, s)) p.var = TOK_NONE;
        str_put(&p.path, "[]");
        p.path_end = p.end = tok_postfix_end(tv, i + 1, b);
        return p;
    }
    p.end = tok_postfix_end(tv, i, b);
    p.path_end = i;
    p.var = var_at(w, i);
    if (p.var == TOK_NONE) return p;
    if (tok_is(tv, i + 1, "(") && i < b) { p.method = i; return p; } /* calls a closure */
    while (p.path_end < p.end) {
        size_t next = p.path_end + 1;
        if (tok_is(tv, next, "[")) {
            str_put(&p.path, "[]");
            p.path_end = tok_match(tv, next);
        } else if ((tok_is(tv, next, ".") || tok_is(tv, next, "->") || tok_is(tv, next, "?->")) && next < p.end) {
            size_t after = next + 1;
            if (!tok_is(tv, next, ".")) {
                if (p.path_end == i && w->vars[p.var].kind == VALUE && !owns_pointee(w, i)) p.var = TOK_NONE;
                str_put(&p.path, "[]");
                if (p.var == TOK_NONE) return p;
            }
            if (tok_is(tv, after + 1, "<")) { size_t m = tok_template_close(tv, after + 1, p.end); if (m != TOK_NONE) after = m; }
            if (tok_is(tv, after + 1, "(") && after < p.end) { p.method = next + 1; return p; }
            str_ch(&p.path, '.');
            str_put(&p.path, tok_text(tv, next + 1));
            p.path_end = next + 1;
        } else break;
    }
    return p;
}

/* Adds the loans of something that refers to place p. */
static void lend_place(const Walk *w, const Place *p, size_t token, LoanList *out) {
    const Var *v;
    const char *more = path_of(p);
    char *whole = NULL;
    size_t i;
    if (p->var == TOK_NONE) return;
    v = &w->vars[p->var];
    if (p->method != TOK_NONE) {
        Str s;
        str_init(&s);
        str_put(&s, more);
        str_put(&s, "[]");
        more = whole = str_take(&s);
    }
    if (v->kind != VALUE) {
        if (v->kind != REFERENCE && !strncmp(more, "[]", 2)) more += 2; /* p->x is a member of what p points to */
        /* through a reference or a pointer: refers to the same owners */
        for (i = 0; i < w->loan_n && i < w->now.loan_n; ++i) {
            const Loan *l = &w->loans[i];
            if (!w->now.loans[i] || l->holder != p->var) continue;
            list_add(out, l->owner, l->path, more, token);
        }
    }
    if (v->kind == VALUE) list_add(out, p->var, "", more, token);
    free(whole);
}

static int names_view(const TokenVec *tv, size_t a, size_t b) {
    static const char *const views[] = { "string_view", "span", "iterator", "const_iterator", "reference_wrapper", NULL };
    for (; a <= b; ++a) if (tok_is_any(tv, a, views) && !tok_is(tv, a + 1, "::")) return 1;
    return 0;
}

/* Capture list and body of the lambda at i. Returns its last token. */
size_t lambda_parts(const TokenVec *tv, size_t i, size_t last, size_t *open, size_t *close) {
    size_t j = tok_match(tv, i);
    *open = *close = TOK_NONE;
    if (j == TOK_NONE) return i;
    for (++j; j <= last && !tok_is(tv, j, "{"); ++j) {
        if (tok_is(tv, j, ";") || tok_is(tv, j, ")") || tok_is(tv, j, "]") || tok_is(tv, j, ",")) return i;
        if (tok_is(tv, j, "(") || tok_is(tv, j, "[")) { j = tok_match(tv, j); if (j == TOK_NONE) return i; }
    }
    if (j > last) return i;
    *open = j;
    *close = tok_match(tv, j);
    return *close == TOK_NONE || *close > last ? i : *close;
}

int is_lambda(const TokenVec *tv, size_t i) {
    static const char *const types[] = { "int", "char", "bool", "float", "double", "long", "short", "unsigned", "signed", "auto", "void", "operator", "delete", NULL };
    if (i > 0 && tok_is_any(tv, i - 1, types)) return 0; /* new char[n] */
    return tok_is(tv, i, "[") && !tok_is(tv, i + 1, "[") && !(i > 0 && (is_operand_before(tv, i - 1) || tok_is(tv, i - 1, "[") || tok_is(tv, i - 1, ">")));
}

/* Loans taken by the reference captures of a lambda. */
static void lend_captures(const Walk *w, size_t intro, size_t last, LoanList *out) {
    const TokenVec *tv = w->tv;
    size_t close = tok_match(tv, intro), open, end, i;
    int all = tok_is(tv, intro + 1, "&") && !tok_is_ident(tv, intro + 2);
    lambda_parts(tv, intro, last, &open, &end);
    for (i = intro + 1; i < close; ++i)
        if (tok_is(tv, i, "&") && tok_is_ident(tv, i + 1)) {
            Place p = read_place(w, i + 1, i + 1);
            lend_place(w, &p, intro, out);
            str_free(&p.path);
        }
    if (!all || open == TOK_NONE || end == TOK_NONE) return;
    for (i = open + 1; i < end; ++i)
        if (var_at(w, i) != TOK_NONE) {
            Place p = read_place(w, i, i);
            lend_place(w, &p, intro, out);
            str_free(&p.path);
        }
}

/* What a type written in a declaration makes of its variable. The template
   arguments do not count: std::vector<int*>& is a reference. */
typedef struct { int pointer, reference, rvalue, view, constant; } TypeShape;

static TypeShape type_shape(const char *type) {
    TypeShape t;
    int depth = 0;
    const char *p;
    memset(&t, 0, sizeof(t));
    if (!type) return t;
    for (p = type; *p; ++p) {
        if (*p == '<') depth++;
        else if (*p == '>') depth--;
        else if (depth) continue;
        else if (*p == '*') { t.pointer = 1; t.constant = 0; }
        else if (*p == '&') { if (t.reference) t.rvalue = 1; t.reference = 1; }
        else if (!strncmp(p, "const", 5)) t.constant = 1;
        else if (!strncmp(p, "string_view", 11) || !strncmp(p, "span<", 5)) t.view = 1;
    }
    return t;
}

/* Is argument number `index` of function `name` taken by reference? `modified`:
   by non-const reference. */
static int parameter_is_reference(const Walk *w, const char *name, size_t index, int modified) {
    const IRIndex *x = ir_index(w->ir);
    size_t k;
    int found = 0;
    for (k = 0; k < x->callable_n; ++k) {
        const IRNode *f = &w->ir->nodes[x->callables[k]];
        int64_t p;
        TypeShape type;
        if ((f->kind != N_FUNCTION && f->kind != N_METHOD) || !f->name || strcmp(f->name, name)) continue;
        p = nth_child(w->ir, f, N_PARAM_DECL, index);
        type = type_shape(p >= 0 ? w->ir->nodes[p].type : NULL);
        if (!type.reference || (modified && (type.rvalue || type.constant))) return 0;
        found = 1;
    }
    return found;
}

/* A task uses the variables of its block, or the object of its call, until it
   is over. Nothing may change them meanwhile: the loan is on what is inside. */
static void lend_task(const Walk *w, size_t a, size_t b, LoanList *out) {
    const TokenVec *tv = w->tv;
    size_t i, last = b;
    int block = tok_is(tv, a, "{") || (tok_is(tv, a, "[") && tok_match(tv, a) != TOK_NONE && tok_is(tv, tok_match(tv, a) + 1, "{"));
    if (!block) { /* the arguments are copied */
        if (!tok_is(tv, b, ")") || tok_match(tv, b) <= a) return;
        last = tok_match(tv, b) - 1;
    }
    for (i = a; i <= last; ++i) {
        Place p;
        if (var_at(w, i) == TOK_NONE) continue;
        p = read_place(w, i, i);
        str_put(&p.path, "[]");
        lend_place(w, &p, a, out);
        str_free(&p.path);
    }
}

/* What the value of a..b refers to, when it is kept in a variable of the given
   kind. `deduced`: the variable is declared with auto. */
static void lend(const Walk *w, size_t a, size_t b, VarKind kind, int deduced, LoanList *out) {
    static const char *const std_lending[] = { "move", "forward", "min", "max", "clamp", "as_const", "get", "ref", "cref", "addressof", "begin", "end", "next", "prev",
        "data", "find", "find_if", "min_element", "max_element", NULL };
    const TokenVec *tv = w->tv;
    size_t i, s, e;
    if (a > b) return;
    while (tok_is(tv, a, "(") && tok_match(tv, a) == b && b > a + 1) { a++; b--; }
    for (i = a; i <= b; ++i) { /* c ? x : y */
        size_t m = tok_match(tv, i);
        if (tok_is(tv, i, "?")) {
            size_t mid = tok_expr_end(tv, i + 1, b);
            lend(w, i + 1, mid, kind, deduced, out);
            if (mid + 2 <= b) lend(w, mid + 2, b, kind, deduced, out);
            return;
        }
        if (m != TOK_NONE && m > i) i = m;
    }
    if (tok_is(tv, a, "spawn") && a < b) { lend_task(w, a + 1, b, out); return; }
    if (is_lambda(tv, a)) { lend_captures(w, a, b, out); return; }
    if (tok_is(tv, a, "&")) {
        Place p = read_place(w, a + 1, b);
        /* &it.value(), &pair.first->second: `it` and `pair` may only point to it */
        int suspected = !w->own || p.var == TOK_NONE || !w->vars[p.var].unknown_type || (p.method == TOK_NONE && !(path_of(&p)[0] == '.' && strchr(path_of(&p), '[')));
        if (suspected) lend_place(w, &p, a, out);
        str_free(&p.path);
        return;
    }
    e = tok_postfix_end(tv, a, b);
    if (tok_is_ident(tv, a) && !is_variable_use(w, a) && tok_is(tv, a + 1, "::")) { /* std::f(...), Type(...) */
        s = a;
        while (tok_is(tv, s + 1, "::") && s + 2 <= b) s += 2;
    } else s = a;
    if (tok_is(tv, s + 1, "<")) { size_t m = tok_template_close(tv, s + 1, b); if (m != TOK_NONE) s = m; }
    if (tok_is_ident(tv, a) && (tok_is(tv, s + 1, "(") || tok_is(tv, s + 1, "{")) && var_at(w, a) == TOK_NONE) {
        size_t open = s + 1, close = tok_match(tv, open), next = open + 1, x, y;
        int view = names_view(tv, a, s), refers = view || !deduced, by_reference = 1;
        int lends_all = tok_is(tv, a, "std") && tok_is_any(tv, s, std_lending);
        if (close == TOK_NONE || close > b || close != (e > close ? e : close)) return; /* f(x).g(): unknown */
        if (tok_is(tv, a, "std") && (tok_is(tv, s, "move") || tok_is(tv, s, "forward"))) refers = kind != VALUE;
        if (tok_is(tv, a, "std") && (tok_is(tv, s, "ref") || tok_is(tv, s, "cref") || tok_is(tv, s, "addressof"))) refers = 1;
        if (!refers || close == open + 1 || (w->own && !view && !lends_all)) return;
        /* The result may refer to the arguments passed as a pointer or a view.
           Without any, to those passed by reference. */
        for (i = 0; !view && tok_next_item(tv, &next, close - 1, 1, &x, &y);) {
            size_t v = var_at(w, x);
            if (tok_is(tv, x, "&") || (v != TOK_NONE && x == y && (w->vars[v].kind == POINTER || w->vars[v].kind == VIEW))) i = 1;
            if (i) by_reference = 0;
        }
        for (next = open + 1, i = 0; tok_next_item(tv, &next, close - 1, 1, &x, &y); ++i) {
            size_t from = tok_is_ident(tv, x) && tok_is(tv, x + 1, "=") ? x + 2 : x, v = var_at(w, from);
            int holder = v != TOK_NONE && w->vars[v].kind != VALUE && w->vars[v].kind != REFERENCE;
            if (!view && !holder && !tok_is(tv, from, "&") && !(by_reference && (lends_all || parameter_is_reference(w, tok_text(tv, s), i, 0)))) continue;
            if (tok_is(tv, from, "&") || is_lambda(tv, from)) lend(w, from, y, kind, 0, out);
            else if (is_variable_use(w, from)) {
                Place p = read_place(w, from, y);
                /* a number or an object passed by value is not referred to */
                if (p.var != TOK_NONE && p.end == y && !w->vars[p.var].copied) {
                    if (view) str_put(&p.path, "[]");
                    lend_place(w, &p, a, out);
                }
                str_free(&p.path);
            }
        }
        return;
    }
    {
        static const char *const lending[] = { "begin", "end", "cbegin", "cend", "rbegin", "rend", "data", "c_str", "find", "get", "lower_bound",
            "upper_bound", "get_if", "subspan", NULL };
        static const char *const elements[] = { "at", "front", "back", "top", "value", "value_or", NULL };
        Place p = read_place(w, a, b);
        int refers = kind != VALUE;
        if (deduced && p.var != TOK_NONE) {
            /* `auto x = v[0]` copies; `auto it = v.begin()` refers to v */
            VarKind from = w->vars[p.var].kind;
            refers = p.method != TOK_NONE ? tok_is_any(tv, p.method, lending) && tok_match(tv, tok_postfix_end(tv, p.method, p.method + 1)) == TOK_NONE
                                          : p.end == p.path_end && !p.path.len && (from == POINTER || from == VIEW || from == CLOSURE);
            if (p.method != TOK_NONE && refers && (tok_is(tv, p.method, "find") || tok_is(tv, p.method, "get"))) {
                /* std::string::find and std::shared_ptr... give a value: only containers and unique_ptr lend */
                TypeRef t;
                refers = 0;
                if (expr_type(w->ir, a, p.path_end, &t)) {
                    refers = tok_is(tv, p.method, "get") ? strstr(t.text.data, "_ptr<") != NULL : strstr(t.text.data, "map<") != NULL || strstr(t.text.data, "set<") != NULL;
                    type_ref_free(&t);
                }
            }
        }
        /* `T* p = v[0]` and `std::string_view s = views[0]` copy a pointer or a
           view out of v: they do not refer to v itself */
        if (kind == POINTER && p.var != TOK_NONE && (p.method == TOK_NONE ? path_of(&p)[0] != 0 : tok_is_any(tv, p.method, elements))) refers = 0;
        /* `auto q = f(); p = q;` copies a pointer too */
        if (kind == POINTER && p.var != TOK_NONE && p.method == TOK_NONE && !path_of(&p)[0] && w->vars[p.var].kind == VALUE && w->vars[p.var].unknown_type) refers = 0;
        /* outside of safe code, the pointers given by get() or
           object.create() are not suspected */
        if (w->own && p.method != TOK_NONE && (tok_is(tv, p.method, "get") || (!tok_is_any(tv, p.method, lending) && !tok_is_any(tv, p.method, elements)))) refers = 0;
        if (kind == VIEW && refers) {
            TypeRef t;
            if (expr_type(w->ir, a, b, &t)) {
                if (strstr(t.text.data, "string_view") || strstr(t.text.data, "span<")) refers = p.var != TOK_NONE && w->vars[p.var].kind != VALUE && !*path_of(&p);
                type_ref_free(&t);
            }
        }
        /* x.f().g() refers to what f() gave, which is unknown */
        if (kind != REFERENCE && p.method != TOK_NONE && tok_is(tv, p.method + 1, "(") && tok_match(tv, p.method + 1) != b) refers = 0;
        if (refers && p.end == b) lend_place(w, &p, a, out);
        str_free(&p.path);
    }
}

/* `&x` given to a constructor or stored in an aggregate. */
static void lend_addresses(const Walk *w, size_t a, size_t b, LoanList *out) {
    size_t i;
    for (i = a; i <= b; ++i) {
        if (tok_is(w->tv, i, "&") && i > 0 && !is_operand_before(w->tv, i - 1) && var_at(w, i + 1) != TOK_NONE) {
            Place p = read_place(w, i + 1, tok_postfix_end(w->tv, i + 1, b));
            if (p.method == TOK_NONE) lend_place(w, &p, i, out);
            str_free(&p.path);
        } else if (is_lambda(w->tv, i)) {
            size_t open, close;
            i = lambda_parts(w->tv, i, b, &open, &close);
        }
    }
}

/* ------------------------------------------------------------------------- */
/* Expressions                                                                */
/* ------------------------------------------------------------------------- */

/* A change made through a reference concerns the object it refers to. */
static void change_place(Walk *w, const Place *p, size_t token) {
    LoanList list = { NULL, 0 };
    size_t i;
    if (p->var == TOK_NONE) return;
    if (w->vars[p->var].kind == VALUE || w->vars[p->var].outer) break_loans_of(w, p->var, path_of(p), BY_CHANGE, token);
    if (w->vars[p->var].kind == REFERENCE) {
        for (i = 0; i < w->loan_n && i < w->now.loan_n; ++i) {
            const Loan *l = &w->loans[i];
            if (!w->now.loans[i] || l->holder != p->var) continue;
            list_add(&list, l->owner, l->path, path_of(p), token);
        }
        for (i = 0; i < list.n; ++i) break_loans_of(w, list.v[i].owner, list.v[i].path, BY_CHANGE, token);
        list_free(&list);
    }
}

/* std::move(x) or std::forward<T>(x): gives x, and the closing parenthesis.
   TOK_NONE for anything else. */
static size_t moved_variable(const Walk *w, size_t i, size_t b, size_t *close) {
    const TokenVec *tv = w->tv;
    size_t open;
    if (!tok_is(tv, i, "std") || !tok_is(tv, i + 1, "::") || !(tok_is(tv, i + 2, "move") || tok_is(tv, i + 2, "forward"))) return TOK_NONE;
    open = i + 3;
    if (tok_is(tv, open, "<")) { open = tok_template_close(tv, open, b); if (open == TOK_NONE) return TOK_NONE; open++; }
    if (!tok_is(tv, open, "(") || !tok_is(tv, open + 2, ")")) return TOK_NONE;
    *close = open + 2;
    return var_at(w, open + 1);
}

/* Numbers, pointers and views are copied by a move: they stay usable. */
static void move_variable(Walk *w, size_t var, size_t token) {
    size_t i;
    if (w->vars[var].copied || w->vars[var].kind == POINTER || w->vars[var].kind == VIEW) return;
    if (w->vars[var].kind == REFERENCE) /* the object itself is moved */
        for (i = 0; i < w->loan_n && i < w->now.loan_n; ++i) {
            const Loan *l = &w->loans[i];
            if (w->now.loans[i] && l->holder == var && !*l->path && w->vars[l->owner].kind == VALUE) move_variable(w, l->owner, token);
        }
    break_loans_of(w, var, "", BY_MOVE, token);
    w->now.vars[var].status = MOVED;
    w->now.vars[var].where = token;
}

static void walk_lambda(Walk *w, size_t i, size_t open, size_t close) {
    State saved, *breaks = w->breaks, *continues = w->continues, *entry = w->entry;
    size_t captures = tok_match(w->tv, i), base = w->var_n, k;
    if (captures > i + 1) walk_expression(w, i + 1, captures - 1);
    /* the body runs later, maybe never: only its uses are checked */
    saved = state_copy(&w->now);
    w->breaks = w->continues = w->entry = NULL;
    w->in_lambda++;
    if (tok_is(w->tv, captures + 1, "(")) { /* parameters hide the outer names */
        size_t next = captures + 2, end = tok_match(w->tv, captures + 1), s, e;
        while (end > next && tok_next_item(w->tv, &next, end - 1, 0, &s, &e)) {
            for (k = s; k < e && !tok_is(w->tv, k + 1, "="); ++k) {}
            if (tok_is_ident(w->tv, k) && k > s) {
                size_t var = declare(w, tok_text(w->tv, k), k, VALUE);
                w->vars[var].outer = 1;
            }
        }
    }
    if (close > open + 1) walk_statements(w, open + 1, close - 1);
    for (k = base; k < w->var_n; ++k) w->vars[k].visible = 0;
    w->in_lambda--;
    w->breaks = breaks;
    w->continues = continues;
    w->entry = entry;
    state_set(&w->now, saved);
}

static size_t walk_match(Walk *w, size_t i);

/* Goes through a..b in the order of the source. Uses are checked at once;
   changes are applied at the end, because the arguments of v.push_back(x)
   are read before v changes. */
static void walk_expression(Walk *w, size_t a, size_t b) {
    static const char *const refills[] = { "clear", "reset", "assign", "emplace", "swap", "resize", NULL };
    const TokenVec *tv = w->tv;
    Place *changed = NULL;
    size_t changed_n = 0, i, assigned = TOK_NONE, value = TOK_NONE;
    if (a > b) return;
    state_reserve(&w->now, w->var_n, w->loan_n);
    /* `x = ...;`: x receives its value at the end */
    if (tok_is(tv, a + 1, "=") && a + 2 <= b && var_at(w, a) != TOK_NONE) { assigned = var_at(w, a); value = a + 2; }
    for (i = value != TOK_NONE ? value : a; i <= b; ++i) {
        size_t var, close, open;
        if (is_lambda(tv, i) && lambda_parts(tv, i, b, &open, &close) != i) { walk_lambda(w, i, open, close); i = close; continue; }
        if (tok_is(tv, i, "match")) { size_t end = walk_match(w, i); if (end != TOK_NONE) { i = end; continue; } }
        if ((tok_is(tv, i, "sizeof") || tok_is(tv, i, "decltype") || tok_is(tv, i, "noexcept")) && tok_is(tv, i + 1, "(")) { i = tok_match(tv, i + 1); continue; }
        if (tok_is(tv, i, "?")) { /* one value or the other */
            size_t middle = tok_expr_end(tv, i + 1, b), end;
            State other;
            if (tok_is(tv, middle + 1, ":") && middle + 2 <= b) {
                end = tok_expr_end(tv, middle + 2, b);
                other = state_copy(&w->now);
                walk_expression(w, i + 1, middle);
                { State first = w->now; w->now = other; other = first; }
                walk_expression(w, middle + 2, end);
                state_merge(&w->now, &other);
                state_free(&other);
                i = end;
                continue;
            }
        }
        var = moved_variable(w, i, b, &close);
        if (var != TOK_NONE) {
            check_use(w, var, close - 1);
            move_variable(w, var, close - 1);
            i = close;
            continue;
        }
        /* f(x) where f takes a non-const reference */
        if (tok_is_ident(tv, i) && tok_is(tv, i + 1, "(") && tok_match(tv, i + 1) != TOK_NONE && tok_match(tv, i + 1) > i + 2) {
            size_t next = i + 2, s, e, index = 0;
            for (; tok_next_item(tv, &next, tok_match(tv, i + 1) - 1, 1, &s, &e); ++index) {
                Place p;
                if (var_at(w, s) == TOK_NONE || !parameter_is_reference(w, tok_text(tv, i), index, 1)) continue;
                p = read_place(w, s, e);
                if (p.end != e || p.method != TOK_NONE) { str_free(&p.path); continue; }
                changed = (Place *)xrealloc(changed, (changed_n + 1) * sizeof(*changed));
                changed[changed_n++] = p;
            }
        }
        /* while ((it = next()) != end) */
        if (tok_is(tv, i + 1, "=") && i > a && tok_is(tv, i - 1, "(") && !(i - 1 > a && (is_operand_before(tv, i - 2) || tok_is(tv, i - 2, ">"))) && var_at(w, i) != TOK_NONE)
            w->now.vars[var_at(w, i)].status = USABLE;
        if (!is_variable_use(w, i) || (tok_is(tv, i + 1, "=") && i > a && (tok_is(tv, i - 1, "(") || tok_is(tv, i - 1, ",") || tok_is(tv, i - 1, "{")))) continue;
        var = var_at(w, i);
        if (var == TOK_NONE) continue;
        {
            Place p = read_place(w, i, b);
            int refilled = 0;
            if (p.method != TOK_NONE && p.method == i + 2 && tok_is_any(tv, p.method, refills) && w->now.vars[var].status == MOVED) {
                w->now.vars[var].status = USABLE;
                refilled = 1;
            }
            /* A(A&& o) : Base(std::move(o)), x(o.x): the base only took its part */
            /* object.pointer = &other; replaces the pointer that was invalid */
            if (w->own && i == a && w->now.vars[var].status == BROKEN && p.path_end > i && tok_is(tv, p.path_end + 1, "=")) w->now.vars[var].status = USABLE;
            if (!refilled && !(w->vars[var].rvalue && w->now.vars[var].status == MOVED && tok_is(tv, i + 1, "."))) check_use(w, var, i);
            if ((p.method != TOK_NONE && p.method != i && changes_object(w, i, p.method - 1, tok_text(tv, p.method))) ||
                (p.method == TOK_NONE && p.path_end > i && tok_is(tv, p.path_end + 1, "=") && p.path_end < b)) {
                /* v.push_back(&x): v keeps the address */
                if (p.method != TOK_NONE && keeps_argument(tok_text(tv, p.method))) {
                    LoanList list = { NULL, 0 };
                    size_t k, end = tok_match(tv, p.method + 1);
                    if (end != TOK_NONE && end > p.method + 2 && (!w->own || tok_is(tv, p.method + 2, "&"))) lend_addresses(w, p.method + 2, end - 1, &list);
                    for (k = 0; k < list.n; ++k) if (list.v[k].owner != var) add_loan(w, var, &list.v[k]);
                    list_free(&list);
                }
                changed = (Place *)xrealloc(changed, (changed_n + 1) * sizeof(*changed));
                changed[changed_n++] = p;
            } else str_free(&p.path);
        }
    }
    for (i = 0; i < changed_n; ++i) {
        change_place(w, &changed[i], a);
        str_free(&changed[i].path);
    }
    free(changed);
    if (assigned != TOK_NONE) {
        Var *v = &w->vars[assigned];
        if (v->kind == REFERENCE) {
            Place p = read_place(w, a, a);
            /* state = next(std::move(state)); fills the object again */
            if (w->now.vars[assigned].status == MOVED) w->now.vars[assigned].status = USABLE;
            check_use(w, assigned, a);
            change_place(w, &p, a);
            str_free(&p.path);
        } else {
            LoanList list = { NULL, 0 };
            size_t k;
            if (v->kind != VALUE) lend(w, value, b, v->kind, v->unknown_type, &list);
            break_loans_of(w, assigned, "", BY_CHANGE, a);
            for (k = 0; k < w->loan_n && k < w->now.loan_n; ++k) if (w->loans[k].holder == assigned) w->now.loans[k] = 0;
            memset(&w->now.vars[assigned], 0, sizeof(w->now.vars[assigned]));
            for (k = 0; k < list.n; ++k) add_loan(w, assigned, &list.v[k]);
            list_free(&list);
        }
    } else if (is_variable_use(w, a) || tok_is(tv, a, "this")) {
        /* member = &local; global = &local; */
        size_t end = tok_postfix_end(tv, a, b);
        if (tok_is(tv, end + 1, "=") && end + 2 <= b && (tok_is(tv, end + 2, "&"))) {
            LoanList list = { NULL, 0 };
            size_t k;
            lend(w, end + 2, b, POINTER, 0, &list);
            for (k = 0; k < list.n; ++k) {
                const Var *o = &w->vars[list.v[k].owner];
                size_t target = var_at(w, a);
                if (target != TOK_NONE && !w->vars[target].outer) { add_loan(w, target, &list.v[k]); continue; }
                if (o->kind == VALUE && !o->outer && !o->is_static && (!w->own || o->own))
                    ir_die_at(w->ir, end + 2, "the address of '%s' is stored in '%s', which lives longer", o->name, tok_text(tv, end));
            }
            list_free(&list);
        }
    }
}

/* ------------------------------------------------------------------------- */
/* Statements                                                                 */
/* ------------------------------------------------------------------------- */

/* Is a..b a type made of numeric words only? */
static int is_copied_type(const TokenVec *tv, size_t a, size_t b) {
    static const char *const words[] = { "const", "static", "constexpr", "int", "char", "bool", "float", "double", "long", "short", "unsigned", "signed", "size_t",
        "int8_t", "int16_t", "int32_t", "int64_t", "uint8_t", "uint16_t", "uint32_t", "uint64_t", "std", "::", "volatile", NULL };
    for (; a <= b; ++a) if (!tok_is_any(tv, a, words)) return 0;
    return 1;
}

static int is_auto(const TokenVec *tv, size_t a, size_t b) {
    for (; a <= b; ++a) if (tok_is(tv, a, "auto")) return 1;
    return 0;
}

/* Declares the variables of a..b. Returns 0 when it is an expression. */
static int walk_declaration(Walk *w, size_t a, size_t b) {
    const TokenVec *tv = w->tv;
    LocalVar *vars;
    size_t n = local_variables(tv, a, b, &vars), k;
    for (k = 0; k < n; ++k) {
        const LocalVar *l = &vars[k];
        LoanList list = { NULL, 0 };
        int automatic = is_auto(tv, l->type_a, l->type_b), has_init = l->init_a <= l->init_b, is_static = 0;
        VarKind kind = l->reference ? REFERENCE : l->pointer ? POINTER : names_view(tv, l->type_a, l->type_b) ? VIEW : VALUE;
        size_t i, var;
        for (i = l->type_a; i <= l->type_b; ++i) if (tok_is(tv, i, "static") || tok_is(tv, i, "thread_local")) is_static = 1;
        if (automatic && has_init && kind == VALUE) kind = is_lambda(tv, l->init_a) || (tok_is(tv, l->init_a, "spawn") && l->init_a < l->init_b) ? CLOSURE : tok_is(tv, l->init_a, "&") ? POINTER : VALUE;
        if (has_init && !(l->binding && k)) walk_expression(w, l->init_a, l->init_b);
        if (has_init) {
            int deduced = automatic && kind == VALUE;
            if (l->range_for || l->binding) {
                if (kind == REFERENCE) {
                    Place p = read_place(w, l->init_a, l->init_b);
                    if (p.end == l->init_b) { if (l->range_for) str_put(&p.path, "[]"); lend_place(w, &p, l->init_a, &list); }
                    str_free(&p.path);
                }
            } else if (kind != VALUE || deduced) lend(w, l->init_a, l->init_b, kind, deduced, &list);
            else if (!tok_is(tv, l->init_a - 1, "=") || tok_is(tv, l->init_a, "{")) lend_addresses(w, l->init_a, l->init_b, &list);
            if (deduced && list.n) kind = VIEW;
        }
        var = declare(w, tok_text(tv, l->name), l->name, kind);
        w->vars[var].is_static = is_static;
        w->vars[var].copied = kind == VALUE && is_copied_type(tv, l->type_a, l->type_b);
        w->vars[var].unknown_type = automatic;
        for (i = 0; i < list.n; ++i) if (list.v[i].owner != var) add_loan(w, var, &list.v[i]);
        list_free(&list);
    }
    free(vars);
    return n > 0;
}

static void walk_simple(Walk *w, size_t a, size_t b) {
    if (a <= b && !walk_declaration(w, a, b)) walk_expression(w, a, b);
}

/* The variables declared since `base` disappear. */
static void end_scope(Walk *w, size_t base) {
    size_t i, k;
    for (i = base; i < w->var_n; ++i) {
        if (!w->vars[i].visible) continue;
        w->vars[i].visible = 0;
        if (w->vars[i].is_static || w->now.dead) continue;
        for (k = 0; k < w->loan_n && k < w->now.loan_n; ++k) {
            const Loan *l = &w->loans[k];
            if (w->now.loans[k] && l->owner == i && w->vars[l->holder].visible && w->vars[l->holder].outer && (!w->own || w->vars[i].own))
                ir_die_at(w->ir, l->token, "the address of '%s' is stored in '%s', which lives longer", w->vars[i].name, w->vars[l->holder].name);
        }
        break_loans_of(w, i, "", BY_END, w->vars[i].declared);
    }
}

/* First variable of a new scope. Names of a finished scope come back at the
   same index when a loop is walked again, hence the visibility flag. */
static uint8_t *begin_scope(const Walk *w, size_t *n) {
    uint8_t *visible = (uint8_t *)xmalloc(w->var_n + 1);
    size_t i;
    for (i = 0; i < w->var_n; ++i) visible[i] = (uint8_t)w->vars[i].visible;
    *n = w->var_n;
    return visible;
}

/* Ends the scope opened by begin_scope: `visible` tells which variables
   existed before. */
static void leave_scope(Walk *w, uint8_t *visible, size_t n) {
    size_t i;
    int *hidden = (int *)xcalloc(n + 1, sizeof(int));
    for (i = 0; i < n; ++i) if (visible[i]) { hidden[i] = 1; }
    /* variables of the outer scopes stay */
    for (i = 0; i < n; ++i) if (hidden[i]) w->vars[i].visible = 2;
    for (i = 0; i < w->var_n; ++i) {
        if (w->vars[i].visible != 1) continue;
        {
            size_t saved = w->var_n;
            w->var_n = i + 1;
            end_scope(w, i);
            w->var_n = saved;
        }
    }
    for (i = 0; i < w->var_n; ++i) if (w->vars[i].visible == 2) w->vars[i].visible = 1;
    free(hidden);
    free(visible);
}

static void walk_statements(Walk *w, size_t a, size_t b) {
    size_t n, i = a;
    uint8_t *visible = begin_scope(w, &n);
    while (i <= b) i = walk_statement(w, i, b) + 1;
    leave_scope(w, visible, n);
}

/* Header of if, while, switch: `init; condition`. */
static void walk_header(Walk *w, size_t a, size_t b) {
    size_t i, start = a;
    for (i = a; i <= b; ++i) {
        size_t m = tok_match(w->tv, i);
        if (tok_is(w->tv, i, ";")) { if (i > start) walk_simple(w, start, i - 1); start = i + 1; }
        else if (m != TOK_NONE && m > i) i = m;
    }
    if (start <= b) walk_simple(w, start, b);
}

typedef struct { size_t cond_a, cond_b, step_a, step_b, pseudo; int endless, after; } Loop;

/* Returns the last token of the loop's body. */
static size_t walk_loop(Walk *w, const Loop *loop, size_t body, size_t last) {
    State breaks = state_dead(), continues = state_dead(), out = state_dead();
    State *saved_breaks = w->breaks, *saved_continues = w->continues, *saved_entry = w->entry;
    size_t end = body;
    int turn;
    w->breaks = &breaks;
    w->continues = &continues;
    w->entry = NULL;
    for (turn = 0; turn < 2; ++turn) {
        State start = state_copy(&w->now);
        if (!loop->after) {
            if (loop->cond_a <= loop->cond_b) walk_simple(w, loop->cond_a, loop->cond_b);
            if (loop->pseudo != TOK_NONE) check_use(w, loop->pseudo, w->vars[loop->pseudo].declared);
            if (!loop->endless) state_merge(&out, &w->now);
        }
        end = walk_statement(w, body, last);
        state_merge(&w->now, &continues);
        if (loop->after && loop->cond_a <= loop->cond_b) walk_expression(w, loop->cond_a, loop->cond_b);
        if (loop->step_a <= loop->step_b && !w->now.dead) walk_expression(w, loop->step_a, loop->step_b);
        if (loop->after && !loop->endless) state_merge(&out, &w->now);
        if (loop->pseudo != TOK_NONE && !w->now.dead) check_use(w, loop->pseudo, w->now.vars[loop->pseudo].where);
        if (turn == 0) state_merge(&w->now, &start);
        state_free(&start);
    }
    if (!loop->after && !loop->endless) state_merge(&out, &w->now);
    state_merge(&out, &breaks);
    state_set(&w->now, out);
    state_free(&breaks);
    state_free(&continues);
    w->breaks = saved_breaks;
    w->continues = saved_continues;
    w->entry = saved_entry;
    return end;
}

/* First token `what` of a..b outside of any bracket. */
static size_t find_top_level(const TokenVec *tv, size_t a, size_t b, const char *what) {
    size_t i;
    for (i = a; i <= b; ++i) {
        size_t m = tok_match(tv, i);
        if (tok_is(tv, i, what)) return i;
        if (m != TOK_NONE && m > i) i = m;
    }
    return TOK_NONE;
}

/* Last token of the statement at i, without walking it. */
static size_t body_end(const Walk *w, size_t i, size_t last) {
    size_t end = tok_is(w->tv, i, "{") ? tok_match(w->tv, i) : find_top_level(w->tv, i, last, ";");
    return end == TOK_NONE || end > last ? last : end;
}

/* The range-for has a hidden variable that borrows the container during the
   whole loop: changing the container breaks it. */
static size_t walk_for(Walk *w, size_t i, size_t last) {
    const TokenVec *tv = w->tv;
    size_t open = i + 1, close = tok_match(tv, open), semi, n, end;
    uint8_t *visible = begin_scope(w, &n);
    Loop loop;
    memset(&loop, 0, sizeof(loop));
    loop.cond_a = loop.step_a = 1;
    loop.pseudo = TOK_NONE;
    semi = find_top_level(tv, open + 1, close - 1, ";");
    if (semi != TOK_NONE && find_top_level(tv, semi + 1, close - 1, ";") != TOK_NONE) {
        size_t second = find_top_level(tv, semi + 1, close - 1, ";");
        if (semi > open + 1) walk_simple(w, open + 1, semi - 1);
        loop.cond_a = semi + 1;
        loop.cond_b = second - 1;
        loop.endless = second == semi + 1;
        loop.step_a = second + 1;
        loop.step_b = close - 1;
    } else { /* range-for, with an optional initialiser */
        size_t start = semi != TOK_NONE ? semi + 1 : open + 1, colon;
        Place range;
        LoanList list = { NULL, 0 };
        if (semi != TOK_NONE) walk_simple(w, open + 1, semi - 1);
        colon = find_top_level(tv, start, close - 1, ":");
        if (colon == TOK_NONE && w->own) { leave_scope(w, visible, n); return body_end(w, close + 1, last); }
        if (colon == TOK_NONE) ir_die_at(w->ir, i, "this loop cannot be checked in safe code");
        range = read_place(w, colon + 1, close - 1);
        if (range.end == close - 1 && range.method == TOK_NONE) {
            str_put(&range.path, "[]");
            lend_place(w, &range, colon, &list);
        }
        str_free(&range.path);
        loop.pseudo = declare(w, "", colon, POINTER); /* the hidden iterator */
        for (n = n + 0, end = 0; end < list.n; ++end) add_loan(w, loop.pseudo, &list.v[end]);
        list_free(&list);
        loop.cond_a = start;
        loop.cond_b = close - 1;
    }
    end = walk_loop(w, &loop, close + 1, last);
    leave_scope(w, visible, n);
    return end;
}

/* Both branches start from the same state. Without else, the second one is
   empty. */
static size_t walk_if(Walk *w, size_t i, size_t last) {
    const TokenVec *tv = w->tv;
    size_t open = tok_is(tv, i + 1, "constexpr") ? i + 2 : i + 1, close = tok_match(tv, open), end, n;
    uint8_t *visible = begin_scope(w, &n);
    State otherwise, taken;
    walk_header(w, open + 1, close - 1);
    otherwise = state_copy(&w->now);
    end = walk_statement(w, close + 1, last);
    taken = w->now;
    w->now = otherwise;
    if (tok_is(tv, end + 1, "else") && end + 1 < last) end = walk_statement(w, end + 2, last);
    state_merge(&w->now, &taken);
    state_free(&taken);
    leave_scope(w, visible, n);
    return end;
}

/* Each case can be reached from the switch or from the case before it: its
   state is the merge of both. */
static size_t walk_switch(Walk *w, size_t i, size_t last) {
    const TokenVec *tv = w->tv;
    size_t close = tok_match(tv, i + 1), end, n, k;
    uint8_t *visible = begin_scope(w, &n);
    State breaks = state_dead(), entry, *saved_breaks = w->breaks, *saved_entry = w->entry;
    int has_default = 0;
    walk_header(w, i + 2, close - 1);
    entry = w->now;
    w->now = state_dead();
    state_reserve(&w->now, w->var_n, w->loan_n);
    w->breaks = &breaks;
    w->entry = &entry;
    end = walk_statement(w, close + 1, last);
    for (k = close + 1; k < end; ++k) if (tok_is(tv, k, "default") && tok_is(tv, k + 1, ":")) has_default = 1;
    if (!has_default) state_merge(&w->now, &entry);
    state_merge(&w->now, &breaks);
    state_free(&breaks);
    state_free(&entry);
    w->breaks = saved_breaks;
    w->entry = saved_entry;
    leave_scope(w, visible, n);
    return end;
}

/* An exception can come from anywhere in the block: the handlers start from
   the merge of the states before and after it. */
static size_t walk_try(Walk *w, size_t i, size_t last) {
    const TokenVec *tv = w->tv;
    State before = state_copy(&w->now), thrown, out;
    size_t end = walk_statement(w, i + 1, last);
    thrown = state_copy(&w->now);
    if (thrown.dead) state_set(&thrown, state_copy(&before)); else state_merge(&thrown, &before);
    out = w->now;
    memset(&w->now, 0, sizeof(w->now));
    while (tok_is(tv, end + 1, "catch") && tok_is(tv, end + 2, "(")) {
        w->now = state_copy(&thrown);
        end = walk_statement(w, tok_match(tv, end + 2) + 1, last);
        state_merge(&out, &w->now);
        state_free(&w->now);
    }
    w->now = out;
    state_free(&thrown);
    state_free(&before);
    return end;
}

/* match at i; returns its last token, or TOK_NONE when `match` is a name. */
static size_t walk_match(Walk *w, size_t i) {
    size_t k, n;
    const IRNode *node = NULL;
    MatchArm *arms;
    State before, out = state_dead();
    for (k = 0; k < w->ir->node_count; ++k) if (w->ir->nodes[k].kind == N_MATCH_STMT && w->ir->nodes[k].first_tok == i) node = &w->ir->nodes[k];
    if (!node) return TOK_NONE;
    walk_expression(w, i + 1, (size_t)node->tok_a);
    n = match_arms(w->ir, node, &arms);
    before = w->now;
    memset(&w->now, 0, sizeof(w->now));
    for (k = 0; k < n; ++k) {
        w->now = state_copy(&before);
        if (arms[k].guard_a != TOK_NONE) walk_expression(w, arms[k].guard_a, arms[k].guard_b);
        if (arms[k].body_a <= arms[k].body_b) {
            if (node->aux) walk_statements(w, arms[k].body_a, arms[k].body_b); else walk_expression(w, arms[k].body_a, arms[k].body_b);
        }
        state_merge(&out, &w->now);
        state_free(&w->now);
    }
    if (node->aux && !(n && arms[n - 1].is_default)) state_merge(&out, &before);
    w->now = out;
    state_free(&before);
    free(arms);
    return (size_t)node->last_tok;
}

/* return a..b */
static void check_return(Walk *w, size_t a, size_t b) {
    const TokenVec *tv = w->tv;
    const char *type = w->fn && w->fn->return_type ? w->fn->return_type : "";
    int deduced = !*type || strstr(type, "auto") != NULL;
    TypeShape shape = type_shape(type);
    LoanList list = { NULL, 0 };
    size_t i, var = a == b ? var_at(w, a) : TOK_NONE;
    if (w->in_lambda || w->now.dead) return;
    if (shape.reference || shape.pointer || shape.view) lend(w, a, b, shape.reference ? REFERENCE : shape.pointer ? POINTER : VIEW, 0, &list);
    else if (is_lambda(tv, a) || (deduced && (tok_is(tv, a, "&") || (var != TOK_NONE && w->vars[var].kind != VALUE && w->vars[var].kind != REFERENCE))) ||
             (var != TOK_NONE && w->vars[var].kind == CLOSURE)) lend(w, a, b, POINTER, 0, &list);
    for (i = 0; i < list.n; ++i) {
        const Var *o = &w->vars[list.v[i].owner];
        if (o->outer || o->rvalue || o->is_static || (o->kind != VALUE && o->kind != CLOSURE)) continue;
        if (w->own && !o->own) continue;
        ir_die_at(w->ir, a, "the function returns a reference to '%s', which is destroyed when it ends", o->name);
    }
    list_free(&list);
}

/* Walks the statement at i and returns its last token. */
static size_t walk_statement(Walk *w, size_t i, size_t last) {
    static const char *const skipped[] = { "using", "typedef", "static_assert", "struct", "class", "enum", "extern", NULL };
    const TokenVec *tv = w->tv;
    size_t end, n, m;
    if (i > last || tok_is(tv, i, ";") || tv->v[i].kind == TK_PP) return i;
    if (tok_is(tv, i, "unsafe") && tok_is(tv, i + 1, "{")) return tok_match(tv, i + 1);
    if (tok_is(tv, i, "safe") && tok_is(tv, i + 1, "{")) i++;
    /* parallel for, parallel { }, lock (m) { }: the same as without the word */
    if (tok_is(tv, i, "parallel") && (tok_is(tv, i + 1, "for") || tok_is(tv, i + 1, "{"))) i++;
    while (tok_is(tv, i, "gpu") && tok_is(tv, i + 1, "for")) i++;
    if (tok_is(tv, i, "lock") && tok_is(tv, i + 1, "(") && tok_match(tv, i + 1) != TOK_NONE && tok_is(tv, tok_match(tv, i + 1) + 1, "{")) i = tok_match(tv, i + 1) + 1;
    if (tok_is(tv, i, "spawn")) { /* a block needs no `;` */
        size_t block = tok_is(tv, i + 1, "[") ? tok_match(tv, i + 1) + 1 : i + 1;
        if (tok_is(tv, block, "{")) {
            end = tok_match(tv, block);
            if (end > block + 1) walk_statements(w, block + 1, end - 1);
            w->now.dead = 0; /* a return in the block ends the task only */
            return end;
        }
    }
    if (tok_is(tv, i, "{")) {
        end = tok_match(tv, i);
        if (end == TOK_NONE || end > last) return last;
        if (end > i + 1) walk_statements(w, i + 1, end - 1);
        return end;
    }
    if (tok_is(tv, i, "if") && (tok_is(tv, i + 1, "(") || tok_is(tv, i + 1, "constexpr"))) return walk_if(w, i, last);
    if (tok_is(tv, i, "for") && tok_is(tv, i + 1, "(")) return walk_for(w, i, last);
    if (tok_is(tv, i, "switch")) return walk_switch(w, i, last);
    if (tok_is(tv, i, "try") && tok_is(tv, i + 1, "{")) return walk_try(w, i, last);
    if (tok_is(tv, i, "while") || tok_is(tv, i, "do")) {
        uint8_t *visible = begin_scope(w, &n);
        Loop loop;
        memset(&loop, 0, sizeof(loop));
        loop.step_a = 1;
        loop.pseudo = TOK_NONE;
        if (tok_is(tv, i, "do")) {
            size_t body_end = tok_is(tv, i + 1, "{") ? tok_match(tv, i + 1) : find_top_level(tv, i + 1, last, ";");
            loop.after = 1;
            m = body_end + 2;
        } else m = i + 1;
        end = tok_match(tv, m);
        if (end == TOK_NONE) return last;
        loop.cond_a = m + 1;
        loop.cond_b = end - 1;
        loop.endless = end == m + 2 && (tok_is(tv, m + 1, "true") || tok_is(tv, m + 1, "1"));
        n = n + 0;
        if (loop.after) { walk_loop(w, &loop, i + 1, last); end++; }
        else end = walk_loop(w, &loop, end + 1, last);
        leave_scope(w, visible, n);
        return end;
    }
    if (tok_is(tv, i, "match")) { end = walk_match(w, i); if (end != TOK_NONE) return end; }
    if (tok_is(tv, i, "case") || (tok_is(tv, i, "default") && tok_is(tv, i + 1, ":"))) {
        while (i < last && !tok_is(tv, i, ":")) i++;
        if (w->entry) state_merge(&w->now, w->entry);
        return i;
    }
    if (tok_is_ident(tv, i) && tok_is(tv, i + 1, ":")) return i + 1; /* label */
    if (tok_is_any(tv, i, skipped)) {
        end = find_top_level(tv, i, last, ";");
        return end == TOK_NONE ? last : end;
    }
    end = find_top_level(tv, i, last, ";");
    if (end == TOK_NONE) end = last + 1;
    if (tok_is(tv, i, "defer")) {
        State saved = state_copy(&w->now);
        if (tok_is(tv, i + 1, "{")) end = tok_match(tv, i + 1);
        if (tok_is(tv, i + 1, "{")) walk_statement(w, i + 1, last); else walk_expression(w, i + 1, end - 1);
        state_set(&w->now, saved);
        return end;
    }
    if (tok_is(tv, i, "return") || tok_is(tv, i, "co_return") || tok_is(tv, i, "throw")) {
        if (end > i + 1) {
            if (tok_is(tv, i, "return")) check_return(w, i + 1, end - 1);
            walk_expression(w, i + 1, end - 1);
        }
        w->now.dead = 1;
        return end;
    }
    if (tok_is(tv, i, "break") || tok_is(tv, i, "continue")) {
        State *to = tok_is(tv, i, "break") ? w->breaks : w->continues;
        if (to) state_merge(to, &w->now);
        w->now.dead = 1;
        return end;
    }
    if (end > i) walk_simple(w, i, end - 1);
    return end;
}

/* ------------------------------------------------------------------------- */
/* Functions                                                                  */
/* ------------------------------------------------------------------------- */

/* The parameters live longer than the body when they are references:
   `outer`. */
static void declare_parameters(Walk *w, const IRNode *fn) {
    int64_t c;
    for (c = fn->first_child; c >= 0; c = w->ir->nodes[c].next_sibling) {
        const IRNode *p = &w->ir->nodes[c];
        TypeShape type = type_shape(p->type);
        Var *v;
        size_t var;
        if (p->kind != N_PARAM_DECL || !p->name || !*p->name) continue;
        var = declare(w, p->name, (size_t)p->first_tok, VALUE); /* may move w->vars */
        v = &w->vars[var];
        v->rvalue = type.rvalue;
        if (type.reference) v->outer = !type.rvalue;
        else if (type.pointer) v->kind = POINTER;
        else if (type.view) v->kind = VIEW;
        v->copied = !type.reference && !strstr(p->type, "::") && is_copied_type(w->tv, (size_t)p->first_tok, (size_t)p->first_tok);
    }
}

/* Walks the statements a..b, body of fn or safe block inside it. */
static void walk_function(const IR *ir, const uint8_t *own, const IRNode *fn, size_t a, size_t b) {
    Walk w;
    size_t i;
    memset(&w, 0, sizeof(w));
    w.ir = ir;
    w.tv = &ir->tokens;
    w.own = own;
    w.fn = fn;
    if (fn) declare_parameters(&w, fn);
    if (fn && fn->kind == N_CONSTRUCTOR && a == (size_t)fn->tok_b + 1) { /* : member(value)... */
        size_t close = tok_match(w.tv, (size_t)fn->tok_a);
        if (tok_is(w.tv, close + 1, ":")) walk_expression(&w, close + 2, (size_t)fn->tok_b - 1);
    }
    if (a <= b) walk_statements(&w, a, b);
    state_free(&w.now);
    for (i = 0; i < w.loan_n; ++i) free(w.loans[i].path);
    free(w.loans);
    free(w.vars);
}

/* Every function and block marked safe. A block already inside a safe
   function is walked with it. */
void check_borrows(const IR *ir, const uint8_t *safe) {
    size_t i;
    for (i = 0; i < ir->node_count; ++i) {
        const IRNode *n = &ir->nodes[i];
        if (n->flags & NF_EXTERNAL_DECL) continue;
        switch (n->kind) {
        case N_FUNCTION: case N_METHOD: case N_CONSTRUCTOR: case N_DESTRUCTOR: case N_OPERATOR_FUNCTION: case N_PROPERTY_GET: case N_PROPERTY_SET:
            if (n->tok_b != UINT64_MAX && safe[n->tok_b]) walk_function(ir, NULL, n, (size_t)n->tok_b + 1, (size_t)n->last_tok - 1);
            break;
        case N_SAFE: /* a block in ordinary code */
            if (n->aux && !safe[n->first_tok] && tok_is(&ir->tokens, (size_t)n->tok_a, "{") && n->tok_b > n->tok_a + 1) {
                int64_t body = enclosing_body(ir, (size_t)n->first_tok);
                walk_function(ir, NULL, body >= 0 ? &ir->nodes[body] : NULL, (size_t)n->tok_a + 1, (size_t)n->tok_b - 1);
            }
            break;
        default: break;
        }
    }
}

void check_own_moves(const IR *ir, const uint8_t *own) {
    size_t i, k;
    for (i = 0; i < ir->node_count; ++i) {
        const IRNode *n = &ir->nodes[i];
        int found = 0;
        if (n->flags & NF_EXTERNAL_DECL) continue;
        switch (n->kind) {
        case N_FUNCTION: case N_METHOD: case N_CONSTRUCTOR: case N_DESTRUCTOR: case N_OPERATOR_FUNCTION: case N_PROPERTY_GET: case N_PROPERTY_SET:
            if (n->tok_b == UINT64_MAX) break;
            for (k = (size_t)n->first_tok; k <= (size_t)n->last_tok && !found; ++k) found = own[k];
            if (found) walk_function(ir, own, n, (size_t)n->tok_b + 1, (size_t)n->last_tok - 1);
            break;
        default: break;
        }
    }
}
