#ifndef MYSH_PARSER_H
#define MYSH_PARSER_H

#include "lexer.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>

typedef enum {
    REDIR_IN,
    REDIR_OUT,
    REDIR_APPEND
} redir_type_t;

typedef struct {
    redir_type_t type;
    char *target;
} redir_t;

typedef struct {
    redir_t *items;
    size_t count;
    size_t capacity;
} redir_list_t;

typedef enum {
    NODE_SIMPLE,
    NODE_SUBSHELL,
    NODE_PIPELINE,
    NODE_AND_OR,
    NODE_LIST
} node_type_t;

typedef enum {
    AND_OR_AND,
    AND_OR_OR
} and_or_op_t;

typedef struct ast_node ast_node_t;

typedef struct {
    ast_node_t *node;
    bool background;
} list_item_t;

struct ast_node {
    node_type_t type;
    union {
        struct {
            char **argv;
            size_t argc;
            size_t cap;
            redir_list_t redirs;
        } simple;

        struct {
            ast_node_t *body;
            redir_list_t redirs;
        } subshell;

        struct {
            ast_node_t **commands;
            size_t count;
            size_t cap;
        } pipeline;

        struct {
            and_or_op_t op;
            ast_node_t *left;
            ast_node_t *right;
        } and_or;

        struct {
            list_item_t *items;
            size_t count;
            size_t cap;
        } list;
    } data;
};

typedef enum {
    PARSE_OK = 0,
    PARSE_ERR_SYNTAX,
    PARSE_ERR_UNSUPPORTED,
    PARSE_ERR_NOMEM
} parser_status_t;

#define PARSER_ERR_MSG_MAX 256

typedef struct {
    parser_status_t status;
    char message[PARSER_ERR_MSG_MAX];
} parser_error_t;

parser_status_t parser_parse(const token_list_t *tokens, ast_node_t **out_root, parser_error_t *out_err);
void ast_free(ast_node_t *node);
void ast_dump(const ast_node_t *node, FILE *out);

#endif
