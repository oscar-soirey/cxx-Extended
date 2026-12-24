/*
 * Parser/ParserInternal.h
 *
 * Parser state and helpers shared between parser translation units.
 */

#ifndef CXXE_PARSER_PARSER_INTERNAL_H
#define CXXE_PARSER_PARSER_INTERNAL_H

#include "Core/Common.h"
#include "Ir/Ir.h"
#include "Lexer/TokenNav.h"

typedef struct {
    IR *ir;
    size_t i;
    size_t end;
    int64_t root;
    char **scope;
    size_t scope_n;
    size_t scope_cap;
    int64_t *pending_decorators; /* parsed, waiting for the declaration they apply to */
    size_t pending_decorator_n;
    size_t pending_decorator_cap;
} Parser;

/* Class whose body is being parsed (NULL at namespace scope). */
typedef struct {
    int64_t node;
    const char *name;  /* "" for an unnamed class */
    uint32_t access;   /* NF_ACCESS_* of the next member */
} ClassScope;

/* What follows a parameter list: qualifiers, constructor initialisers, body. */
typedef struct {
    size_t init_colon; /* `:` of a constructor initialiser list, or TOK_NONE */
    size_t body_open;  /* `{` of the body, or TOK_NONE for a declaration */
    size_t end;        /* last token: `}` or `;` */
} FunctionShape;

/* ParserCore.c: tokens, scopes and node attributes */
const char *pt(Parser *p, size_t i);
uint32_t pk(Parser *p, size_t i);
int is_word_tok(Parser *p, size_t i);
int is_keyword(const char *s);
int is_identifier(Parser *p, size_t i);
size_t find_matching(Parser *p, size_t open_i, size_t end);
size_t find_stmt_end(Parser *p, size_t i, size_t end);
char *token_range_text(Parser *p, size_t a, size_t b);
char *join_qualified(Parser *p, size_t a, size_t b);
char *scope_qualified(Parser *p, const char *name);
void scope_push(Parser *p, const char *name);
void scope_pop(Parser *p);
void node_set_name(IR *ir, int64_t id, const char *s);
void node_set_qualified(IR *ir, int64_t id, const char *s);
void node_set_type(IR *ir, int64_t id, const char *s);
void node_set_return(IR *ir, int64_t id, const char *s);
void node_set_value(IR *ir, int64_t id, const char *s);
void node_set_resolved(IR *ir, int64_t id, const char *s);
void node_set_value_range(Parser *p, int64_t id, size_t a, size_t b);
void node_set_type_range(Parser *p, int64_t id, size_t a, size_t b);
void node_set_return_range(Parser *p, int64_t id, size_t a, size_t b);
void node_set_qualified_scope(Parser *p, int64_t id, const char *name);
void node_set_name_range_owned(IR *ir, int64_t id, char *s);
void node_set_resolved_owned_scope(Parser *p, int64_t id, const char *name);

/* ParseDecorators.c / ParseCustomDecorators.c */
void parser_apply_pending(Parser *p, int64_t target);
void parse_custom_decorator_template_decl(Parser *p, int64_t parent, size_t template_i, size_t template_close);
void parse_decorator_sequence(Parser *p, size_t *io_i, size_t b);
/* `type @name(...) -> func(...) { ... }` at a: parses it and returns its last
   token, or TOK_NONE when a does not start a decorator declaration. */
size_t parse_custom_decorator_decl(Parser *p, size_t a, size_t b, int64_t parent);

/* ParseExpressions.c: recognises CXXE constructs in the code a..b */
void add_expr_nodes(Parser *p, int64_t parent, size_t a, size_t b);

/* ParseDeclarations.c */
void infer_decl_name_type(Parser *p, size_t a, size_t b, int64_t n);
void parse_parameters(Parser *p, int64_t fn, size_t a, size_t b);
void parse_attributes(Parser *p, size_t a, size_t b, int64_t parent);
int function_shape(Parser *p, size_t close_paren, size_t b, FunctionShape *out);
/* Function declared or defined at a; returns its last token or TOK_NONE. */
size_t parse_function(Parser *p, size_t a, size_t b, int64_t parent, const ClassScope *cls);
/* Variable or field declaration a..end (end is its `;`). */
void parse_variable(Parser *p, size_t a, size_t end, int64_t parent, const ClassScope *cls);

/* ParsePreprocessor.c */
const char *pp_keyword(const char *s);
void parse_preprocessor(Parser *p, size_t i, int64_t parent);

/* ParseClasses.c */
int64_t property_child_kind(const IR *ir, const IRNode *prop, NodeKind kind);
int property_has_get(const IR *ir, const IRNode *prop);
int property_has_set(const IR *ir, const IRNode *prop);
void mark_access(IR *ir, int64_t node, uint32_t access);
/* Class, struct, union or enum definition/forward declaration at a; returns
   its last token, or TOK_NONE when `struct X` is only an elaborated type. */
size_t parse_class(Parser *p, size_t a, size_t b, int64_t parent, const ClassScope *outer);
size_t parse_enum(Parser *p, size_t a, size_t b, int64_t parent, const ClassScope *outer);
size_t parse_property(Parser *p, size_t a, size_t b, const ClassScope *cls);

/* Parser.c */
void parse_items(Parser *p, size_t a, size_t b, int64_t parent, ClassScope *cls);

/* ParseTry.c. Returns 0 for a C++ try block. */
int parse_try(Parser *p, int64_t parent, size_t i, size_t b);

/* ParseOwn.c */
/* Removes the words `own`, once: see Token.own. */
void take_own_words(IR *ir);

/* ParseSafe.c */
/* Does the file define this name as a macro? */
int is_macro_name(const TokenVec *tv, const char *name);
/* `safe` or `unsafe` in front of the declaration at i + 1: returns its node,
   whose tok_b must be set to the end of the declaration, or -1. */
int64_t parse_safe_declaration(Parser *p, size_t i, size_t b, int64_t parent, const ClassScope *cls);
int parse_safe_block(Parser *p, int64_t parent, size_t i, size_t b);

/* ParseParallel.c. Each one returns 0 when the word at i is an ordinary name. */
int parse_spawn(Parser *p, int64_t parent, size_t i, size_t b, int statement);
int parse_parallel(Parser *p, int64_t parent, size_t i, size_t b);
int parse_lock(Parser *p, int64_t parent, size_t i, size_t b);
int parse_gpu_for(Parser *p, int64_t parent, size_t i, size_t b);

#endif /* CXXE_PARSER_PARSER_INTERNAL_H */
