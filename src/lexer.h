#ifndef MYSH_LEXER_H
#define MYSH_LEXER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>

typedef enum {
    TOKEN_WORD,
    TOKEN_PIPE,
    TOKEN_AND_IF,
    TOKEN_OR_IF,
    TOKEN_AMP,
    TOKEN_SEMI,
    TOKEN_LPAREN,
    TOKEN_RPAREN,
    TOKEN_REDIR_IN,
    TOKEN_REDIR_OUT,
    TOKEN_REDIR_APPEND,
    TOKEN_NEWLINE,
    TOKEN_EOF
} token_type_t;

typedef struct {
    token_type_t type;
    char *value;
} token_t;

typedef struct {
    token_t *tokens;
    size_t count;
    size_t capacity;
} token_list_t;

typedef enum {
    LEX_OK = 0,
    LEX_ERR_UNCLOSED_SINGLE_QUOTE,
    LEX_ERR_UNCLOSED_DOUBLE_QUOTE,
    LEX_ERR_TRAILING_BACKSLASH,
    LEX_ERR_UNSUPPORTED,
    LEX_ERR_NOMEM
} lexer_status_t;

#define LEXER_ERR_MSG_MAX 256

typedef struct {
    lexer_status_t status;
    char message[LEXER_ERR_MSG_MAX];
} lexer_error_t;

lexer_status_t lexer_tokenize(const char *input, token_list_t *out_list, lexer_error_t *out_err);
void token_list_free(token_list_t *list);
void token_list_dump(const token_list_t *list, FILE *out);
const char *token_type_name(token_type_t type);
const char *token_type_symbol(token_type_t type);
bool lexer_needs_line_continuation(const char *input, bool allow_unclosed_quotes);

#endif
