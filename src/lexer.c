#include "lexer.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

#define INITIAL_TOKENS_CAP 16
#define INITIAL_WORD_CAP 32

typedef struct {
    char *data;
    size_t len;
    size_t cap;
    bool active;
    bool quoted;
} word_buf_t;

typedef struct {
    const char *input;
    size_t pos;
    word_buf_t wb;
    token_list_t *out_list;
    lexer_error_t *out_err;
} lexer_ctx_t;

static lexer_status_t fail_lex(lexer_ctx_t *ctx, lexer_status_t status, const char *msg) {
    if (ctx->out_err != nullptr) {
        ctx->out_err->status = status;
        snprintf(ctx->out_err->message, sizeof(ctx->out_err->message), "%s", msg);
    }
    free(ctx->wb.data);
    token_list_free(ctx->out_list);
    return status;
}

static bool word_push(word_buf_t *wb, char c) {
    wb->active = true;
    if (wb->len + 1 >= wb->cap) {
        size_t new_cap = (wb->cap == 0) ? INITIAL_WORD_CAP : wb->cap * 2;
        char *new_data = realloc(wb->data, new_cap);
        if (new_data == nullptr) {
            return false;
        }
        wb->data = new_data;
        wb->cap = new_cap;
    }
    wb->data[wb->len++] = c;
    wb->data[wb->len] = '\0';
    return true;
}

static bool token_push(token_list_t *list, token_type_t type, const char *word_val) {
    if (list->count >= list->capacity) {
        size_t new_cap = (list->capacity == 0) ? INITIAL_TOKENS_CAP : list->capacity * 2;
        token_t *new_tokens = realloc(list->tokens, new_cap * sizeof(token_t));
        if (new_tokens == nullptr) {
            return false;
        }
        list->tokens = new_tokens;
        list->capacity = new_cap;
    }

    char *dup = nullptr;
    if (word_val != nullptr) {
        size_t len = strlen(word_val);
        dup = malloc(len + 1);
        if (dup == nullptr) {
            return false;
        }
        memcpy(dup, word_val, len + 1);
    }

    list->tokens[list->count++] = (token_t){ .type = type, .value = dup };
    return true;
}

static bool flush_word(token_list_t *list, word_buf_t *wb) {
    if (!wb->active) {
        return true;
    }
    if (!token_push(list, TOKEN_WORD, wb->data != nullptr ? wb->data : "")) {
        return false;
    }
    wb->len = 0;
    if (wb->data != nullptr) {
        wb->data[0] = '\0';
    }
    wb->active = false;
    wb->quoted = false;
    return true;
}

static size_t line_cont_len(const char *s, size_t pos) {
    if (s[pos] != '\\') {
        return 0;
    }
    if (s[pos + 1] == '\n') {
        return 2;
    }
    if (s[pos + 1] == '\r' && s[pos + 2] == '\n') {
        return 3;
    }
    return 0;
}

static bool is_fd_prefix(const word_buf_t *wb) {
    if (!wb->active || wb->quoted || wb->len == 0) {
        return false;
    }
    if (wb->len >= 3 && wb->data[0] == '{' && wb->data[wb->len - 1] == '}') {
        return true;
    }
    for (size_t i = 0; i < wb->len; ++i) {
        if (!isdigit((unsigned char)wb->data[i])) {
            return false;
        }
    }
    return true;
}

static bool is_operator_meta(char c) {
    return c == '|' || c == '&' || c == ';' ||
           c == '(' || c == ')' || c == '<' || c == '>';
}

static lexer_status_t scan_operator(lexer_ctx_t *ctx) {
    char c = ctx->input[ctx->pos];

    if ((c == '<' || c == '>') && is_fd_prefix(&ctx->wb)) {
        return fail_lex(ctx, LEX_ERR_UNSUPPORTED,
                        "unsupported redirection with explicit file descriptor");
    }
    if (!flush_word(ctx->out_list, &ctx->wb)) {
        return fail_lex(ctx, LEX_ERR_NOMEM, "out of memory");
    }

    size_t next_pos = ctx->pos + 1;
    while (line_cont_len(ctx->input, next_pos) > 0 &&
           ctx->input[next_pos + line_cont_len(ctx->input, next_pos)] != '\0') {
        next_pos += line_cont_len(ctx->input, next_pos);
    }
    char next_c = ctx->input[next_pos];

    if ((c == '|' && next_c == '&') || (c == '&' && next_c == '>') ||
        (c == ';' && next_c == ';') || (c == '<' && (next_c == '<' || next_c == '>' || next_c == '&')) ||
        (c == '>' && (next_c == '|' || next_c == '&'))) {
        return fail_lex(ctx, LEX_ERR_UNSUPPORTED, "unsupported operator");
    }

    token_type_t type;
    bool two_char = false;

    if (c == '|' && next_c == '|')      { type = TOKEN_OR_IF;        two_char = true; }
    else if (c == '&' && next_c == '&') { type = TOKEN_AND_IF;       two_char = true; }
    else if (c == '>' && next_c == '>') { type = TOKEN_REDIR_APPEND; two_char = true; }
    else if (c == '|')                  { type = TOKEN_PIPE; }
    else if (c == '&')                  { type = TOKEN_AMP; }
    else if (c == ';')                  { type = TOKEN_SEMI; }
    else if (c == '(')                  { type = TOKEN_LPAREN; }
    else if (c == ')')                  { type = TOKEN_RPAREN; }
    else if (c == '<')                  { type = TOKEN_REDIR_IN; }
    else                                { type = TOKEN_REDIR_OUT; }

    if (!token_push(ctx->out_list, type, nullptr)) {
        return fail_lex(ctx, LEX_ERR_NOMEM, "out of memory");
    }
    ctx->pos = two_char ? (next_pos + 1) : (ctx->pos + 1);
    return LEX_OK;
}

static lexer_status_t scan_single_quotes(lexer_ctx_t *ctx) {
    ctx->wb.active = true;
    ctx->wb.quoted = true;
    ctx->pos++;

    while (ctx->input[ctx->pos] != '\0' && ctx->input[ctx->pos] != '\'') {
        if (!word_push(&ctx->wb, ctx->input[ctx->pos++])) {
            return fail_lex(ctx, LEX_ERR_NOMEM, "out of memory");
        }
    }
    if (ctx->input[ctx->pos] != '\'') {
        return fail_lex(ctx, LEX_ERR_UNCLOSED_SINGLE_QUOTE, "syntax error: unclosed single quote");
    }
    ctx->pos++;
    return LEX_OK;
}

static lexer_status_t scan_double_quotes(lexer_ctx_t *ctx) {
    ctx->wb.active = true;
    ctx->wb.quoted = true;
    ctx->pos++;

    while (ctx->input[ctx->pos] != '\0' && ctx->input[ctx->pos] != '"') {
        if (ctx->input[ctx->pos] == '\\') {
            size_t clen = line_cont_len(ctx->input, ctx->pos);
            if (clen > 0) {
                if (ctx->input[ctx->pos + clen] == '\0') {
                    return fail_lex(ctx, LEX_ERR_TRAILING_BACKSLASH,
                                    "syntax error: trailing backslash at end of line");
                }
                ctx->pos += clen;
                continue;
            }
            char next = ctx->input[ctx->pos + 1];
            if (next == '\0') {
                return fail_lex(ctx, LEX_ERR_UNCLOSED_DOUBLE_QUOTE,
                                "syntax error: unclosed double quote");
            }
            if (next == '"' || next == '\\') {
                ctx->pos++;
            }
        }
        if (!word_push(&ctx->wb, ctx->input[ctx->pos++])) {
            return fail_lex(ctx, LEX_ERR_NOMEM, "out of memory");
        }
    }
    if (ctx->input[ctx->pos] != '"') {
        return fail_lex(ctx, LEX_ERR_UNCLOSED_DOUBLE_QUOTE, "syntax error: unclosed double quote");
    }
    ctx->pos++;
    return LEX_OK;
}

lexer_status_t lexer_tokenize(const char *input, token_list_t *out_list, lexer_error_t *out_err) {
    if (out_list == nullptr || input == nullptr) {
        return LEX_ERR_NOMEM;
    }
    *out_list = (token_list_t){ 0 };
    if (out_err != nullptr) {
        *out_err = (lexer_error_t){ 0 };
    }

    lexer_ctx_t ctx = { .input = input, .out_list = out_list, .out_err = out_err };

    while (ctx.input[ctx.pos] != '\0') {
        size_t clen = line_cont_len(ctx.input, ctx.pos);
        if (clen > 0) {
            if (ctx.input[ctx.pos + clen] == '\0') {
                return fail_lex(&ctx, LEX_ERR_TRAILING_BACKSLASH,
                                "syntax error: trailing backslash at end of line");
            }
            ctx.pos += clen;
            continue;
        }

        char c = ctx.input[ctx.pos];

        if (c == ' ' || c == '\t' || (c == '\r' && ctx.input[ctx.pos + 1] == '\n')) {
            if (!flush_word(ctx.out_list, &ctx.wb)) {
                return fail_lex(&ctx, LEX_ERR_NOMEM, "out of memory");
            }
            ctx.pos++;
        } else if (c == '\n') {
            if (!flush_word(ctx.out_list, &ctx.wb) ||
                !token_push(ctx.out_list, TOKEN_NEWLINE, nullptr)) {
                return fail_lex(&ctx, LEX_ERR_NOMEM, "out of memory");
            }
            ctx.pos++;
        } else if (c == '#' && !ctx.wb.active) {
            while (ctx.input[ctx.pos] != '\0' && ctx.input[ctx.pos] != '\n') {
                ctx.pos++;
            }
        } else if (is_operator_meta(c)) {
            lexer_status_t st = scan_operator(&ctx);
            if (st != LEX_OK) {
                return st;
            }
        } else if (c == '\'') {
            lexer_status_t st = scan_single_quotes(&ctx);
            if (st != LEX_OK) {
                return st;
            }
        } else if (c == '"') {
            lexer_status_t st = scan_double_quotes(&ctx);
            if (st != LEX_OK) {
                return st;
            }
        } else if (c == '\\') {
            if (ctx.input[ctx.pos + 1] == '\0') {
                return fail_lex(&ctx, LEX_ERR_TRAILING_BACKSLASH,
                                "syntax error: trailing backslash at end of line");
            }
            ctx.wb.quoted = true;
            if (!word_push(&ctx.wb, ctx.input[ctx.pos + 1])) {
                return fail_lex(&ctx, LEX_ERR_NOMEM, "out of memory");
            }
            ctx.pos += 2;
        } else {
            if (!word_push(&ctx.wb, c)) {
                return fail_lex(&ctx, LEX_ERR_NOMEM, "out of memory");
            }
            ctx.pos++;
        }
    }

    if (!flush_word(ctx.out_list, &ctx.wb) ||
        !token_push(ctx.out_list, TOKEN_EOF, nullptr)) {
        return fail_lex(&ctx, LEX_ERR_NOMEM, "out of memory");
    }

    free(ctx.wb.data);
    return LEX_OK;
}

void token_list_free(token_list_t *list) {
    if (list == nullptr) {
        return;
    }
    for (size_t i = 0; i < list->count; ++i) {
        free(list->tokens[i].value);
    }
    free(list->tokens);
    *list = (token_list_t){ 0 };
}

const char *token_type_name(token_type_t type) {
    switch (type) {
        case TOKEN_WORD:         return "WORD";
        case TOKEN_PIPE:         return "PIPE";
        case TOKEN_AND_IF:       return "AND_IF";
        case TOKEN_OR_IF:        return "OR_IF";
        case TOKEN_AMP:          return "AMP";
        case TOKEN_SEMI:         return "SEMI";
        case TOKEN_LPAREN:       return "LPAREN";
        case TOKEN_RPAREN:       return "RPAREN";
        case TOKEN_REDIR_IN:     return "REDIR_IN";
        case TOKEN_REDIR_OUT:    return "REDIR_OUT";
        case TOKEN_REDIR_APPEND: return "REDIR_APPEND";
        case TOKEN_NEWLINE:      return "NEWLINE";
        case TOKEN_EOF:          return "EOF";
    }
    return "UNKNOWN";
}

const char *token_type_symbol(token_type_t type) {
    switch (type) {
        case TOKEN_WORD:         return nullptr;
        case TOKEN_PIPE:         return "|";
        case TOKEN_AND_IF:       return "&&";
        case TOKEN_OR_IF:        return "||";
        case TOKEN_AMP:          return "&";
        case TOKEN_SEMI:         return ";";
        case TOKEN_LPAREN:       return "(";
        case TOKEN_RPAREN:       return ")";
        case TOKEN_REDIR_IN:     return "<";
        case TOKEN_REDIR_OUT:    return ">";
        case TOKEN_REDIR_APPEND: return ">>";
        case TOKEN_NEWLINE:      return "\\n";
        case TOKEN_EOF:          return "EOF";
    }
    return nullptr;
}

void token_list_dump(const token_list_t *list, FILE *out) {
    if (list == nullptr || out == nullptr) {
        return;
    }
    for (size_t i = 0; i < list->count; ++i) {
        const token_t *tok = &list->tokens[i];
        if (tok->type == TOKEN_EOF || tok->type == TOKEN_NEWLINE) {
            continue;
        }
        if (tok->type == TOKEN_WORD) {
            fprintf(out, "WORD(%s)\n", tok->value != nullptr ? tok->value : "");
        } else {
            fprintf(out, "%s(%s)\n", token_type_name(tok->type), token_type_symbol(tok->type));
        }
    }
}

bool lexer_needs_line_continuation(const char *input, bool allow_unclosed_quotes) {
    token_list_t tmp = { 0 };
    lexer_status_t st = lexer_tokenize(input, &tmp, nullptr);
    token_list_free(&tmp);

    if (st == LEX_ERR_TRAILING_BACKSLASH) {
        return true;
    }
    if (allow_unclosed_quotes &&
        (st == LEX_ERR_UNCLOSED_SINGLE_QUOTE || st == LEX_ERR_UNCLOSED_DOUBLE_QUOTE)) {
        return true;
    }
    return false;
}
