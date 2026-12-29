// The syntax tree the parser builds and the compiler walks.
#pragma once
#include "py.h"

typedef struct Node Node;
typedef struct { Node **xs; int n, cap; } NodeList;

enum NodeKind {
    // expressions
    E_NAME, E_CONST, E_JOINEDSTR, E_FORMATTED, E_TUPLE, E_LIST, E_SET, E_DICT, E_STARRED,
    E_ATTR, E_SUBSCR, E_SLICE, E_CALL, E_KEYWORD, E_BINOP, E_UNARY, E_BOOLOP, E_COMPARE,
    E_IFEXP, E_LAMBDA, E_LISTCOMP, E_SETCOMP, E_DICTCOMP, E_GENEXP, E_COMPREHENSION,
    E_YIELD, E_YIELDFROM, E_NAMEDEXPR, E_AWAIT,
    // statements
    S_EXPR, S_ASSIGN, S_AUGASSIGN, S_ANNASSIGN, S_IF, S_WHILE, S_FOR, S_BREAK, S_CONTINUE,
    S_PASS, S_RETURN, S_RAISE, S_DEL, S_GLOBAL, S_NONLOCAL, S_ASSERT, S_IMPORT, S_IMPORTFROM,
    S_FUNCDEF, S_CLASSDEF, S_TRY, S_WITH, S_MATCH,
    // parts
    P_ALIAS, P_HANDLER, P_WITHITEM, P_ARG, P_MATCHCASE,
    // match patterns
    PAT_VALUE, PAT_CAPTURE, PAT_WILDCARD, PAT_SEQUENCE, PAT_STAR, PAT_MAPPING, PAT_CLASS,
    PAT_OR, PAT_AS,
};

typedef struct {
    NodeList args;          // P_ARG: v name, a default (or NULL); positional-only ones first
    int posonly;
    Obj *vararg, *kwarg;    // names or NULL
    NodeList kwonly;        // P_ARG with a default or NULL
} Args;

struct Node {
    int kind, line, op;
    Obj *v, *v2;
    Node *a, *b, *c;
    NodeList body, orelse, list, list2, final;
    Args *args;
    void *scope;            // the scope a function, class, lambda or comprehension opens
};

Node *parse_source(const char *src, const char *filename, int mode, Obj **err);
const char *node_kind_name(int k);
void *arena_alloc(size_t n);
void arena_free_all(void);
void nl_push(NodeList *l, Node *n);
