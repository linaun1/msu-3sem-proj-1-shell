#include "parser.h"

#include <stdlib.h>
#include <string.h>

#define INITIAL_CAP 4

typedef struct {
    const token_list_t *tokens;
    size_t pos;
    parser_status_t status;
    parser_error_t *out_err;
} parser_ctx_t;

static ast_node_t *parse_list(parser_ctx_t *ctx, bool stop_at_rparen);

static const token_t *cur_tok(const parser_ctx_t *ctx) {
    return &ctx->tokens->tokens[ctx->pos];
}

static void *fail_parse(parser_ctx_t *ctx, parser_status_t st, const char *msg) {
    if (ctx->status == PARSE_OK) {
        ctx->status = st;
        if (ctx->out_err != nullptr) {
            ctx->out_err->status = st;
            snprintf(ctx->out_err->message, sizeof(ctx->out_err->message), "%s", msg);
        }
    }
    return nullptr;
}

static char *dup_str(const char *s) {
    size_t len = strlen(s);
    char *copy = malloc(len + 1);
    if (copy != nullptr) {
        memcpy(copy, s, len + 1);
    }
    return copy;
}

static ast_node_t *alloc_node(parser_ctx_t *ctx, node_type_t type) {
    ast_node_t *node = calloc(1, sizeof(ast_node_t));
    if (node == nullptr) {
        return fail_parse(ctx, PARSE_ERR_NOMEM, "out of memory");
    }
    node->type = type;
    return node;
}

static bool is_redir_tok(token_type_t type) {
    return type == TOKEN_REDIR_IN ||
           type == TOKEN_REDIR_OUT ||
           type == TOKEN_REDIR_APPEND;
}

static bool parse_redirection(parser_ctx_t *ctx, redir_list_t *redirs) {
    token_type_t tok_type = cur_tok(ctx)->type;
    ctx->pos++;

    if (cur_tok(ctx)->type != TOKEN_WORD || cur_tok(ctx)->value == nullptr) {
        fail_parse(ctx, PARSE_ERR_SYNTAX, "syntax error: expected filename after redirection");
        return false;
    }

    const char *path = cur_tok(ctx)->value;
    if (strncmp(path, "/dev/tcp/", 9) == 0 || strncmp(path, "/dev/udp/", 9) == 0) {
        fail_parse(ctx, PARSE_ERR_UNSUPPORTED, "unsupported redirection path");
        return false;
    }

    if (redirs->count >= redirs->capacity) {
        size_t new_cap = (redirs->capacity == 0) ? INITIAL_CAP : redirs->capacity * 2;
        redir_t *new_items = realloc(redirs->items, new_cap * sizeof(redir_t));
        if (new_items == nullptr) {
            fail_parse(ctx, PARSE_ERR_NOMEM, "out of memory");
            return false;
        }
        redirs->items = new_items;
        redirs->capacity = new_cap;
    }

    char *target = dup_str(path);
    if (target == nullptr) {
        fail_parse(ctx, PARSE_ERR_NOMEM, "out of memory");
        return false;
    }

    redir_type_t rtype = REDIR_IN;
    if (tok_type == TOKEN_REDIR_OUT) {
        rtype = REDIR_OUT;
    } else if (tok_type == TOKEN_REDIR_APPEND) {
        rtype = REDIR_APPEND;
    }

    redirs->items[redirs->count++] = (redir_t){ .type = rtype, .target = target };
    ctx->pos++;
    return true;
}

static bool push_arg(parser_ctx_t *ctx, ast_node_t *node, const char *word) {
    if (node->data.simple.argc + 1 >= node->data.simple.cap) {
        size_t new_cap = (node->data.simple.cap == 0) ? INITIAL_CAP : node->data.simple.cap * 2;
        char **new_argv = realloc(node->data.simple.argv, new_cap * sizeof(char *));
        if (new_argv == nullptr) {
            fail_parse(ctx, PARSE_ERR_NOMEM, "out of memory");
            return false;
        }
        node->data.simple.argv = new_argv;
        node->data.simple.cap = new_cap;
    }

    char *arg = dup_str(word);
    if (arg == nullptr) {
        fail_parse(ctx, PARSE_ERR_NOMEM, "out of memory");
        return false;
    }

    node->data.simple.argv[node->data.simple.argc++] = arg;
    node->data.simple.argv[node->data.simple.argc] = nullptr;
    return true;
}

static ast_node_t *parse_simple(parser_ctx_t *ctx) {
    ast_node_t *node = alloc_node(ctx, NODE_SIMPLE);
    if (node == nullptr) {
        return nullptr;
    }

    while (true) {
        token_type_t t = cur_tok(ctx)->type;
        if (t == TOKEN_WORD) {
            if (!push_arg(ctx, node, cur_tok(ctx)->value)) {
                ast_free(node);
                return nullptr;
            }
            ctx->pos++;
        } else if (is_redir_tok(t)) {
            if (!parse_redirection(ctx, &node->data.simple.redirs)) {
                ast_free(node);
                return nullptr;
            }
        } else {
            break;
        }
    }

    if (node->data.simple.argc == 0) {
        ast_free(node);
        return fail_parse(ctx, PARSE_ERR_SYNTAX, "syntax error: missing command name");
    }

    return node;
}

static ast_node_t *parse_subshell(parser_ctx_t *ctx) {
    ctx->pos++;

    while (cur_tok(ctx)->type == TOKEN_NEWLINE) {
        ctx->pos++;
    }
    if (cur_tok(ctx)->type == TOKEN_RPAREN) {
        return fail_parse(ctx, PARSE_ERR_SYNTAX, "syntax error: empty subshell");
    }

    ast_node_t *body = parse_list(ctx, true);
    if (body == nullptr) {
        return nullptr;
    }

    if (cur_tok(ctx)->type != TOKEN_RPAREN) {
        ast_free(body);
        return fail_parse(ctx, PARSE_ERR_SYNTAX, "syntax error: expected ')'");
    }
    ctx->pos++;

    ast_node_t *node = alloc_node(ctx, NODE_SUBSHELL);
    if (node == nullptr) {
        ast_free(body);
        return nullptr;
    }
    node->data.subshell.body = body;

    while (is_redir_tok(cur_tok(ctx)->type)) {
        if (!parse_redirection(ctx, &node->data.subshell.redirs)) {
            ast_free(node);
            return nullptr;
        }
    }

    return node;
}

static ast_node_t *parse_command(parser_ctx_t *ctx) {
    token_type_t t = cur_tok(ctx)->type;
    if (t == TOKEN_LPAREN) {
        return parse_subshell(ctx);
    }
    if (t == TOKEN_WORD || is_redir_tok(t)) {
        return parse_simple(ctx);
    }
    return fail_parse(ctx, PARSE_ERR_SYNTAX, "syntax error: expected command");
}

static bool push_pipeline_cmd(parser_ctx_t *ctx, ast_node_t *pipe_node, ast_node_t *cmd) {
    if (pipe_node->data.pipeline.count >= pipe_node->data.pipeline.cap) {
        size_t new_cap = (pipe_node->data.pipeline.cap == 0)
                             ? INITIAL_CAP
                             : pipe_node->data.pipeline.cap * 2;
        ast_node_t **new_cmds = realloc(pipe_node->data.pipeline.commands,
                                        new_cap * sizeof(ast_node_t *));
        if (new_cmds == nullptr) {
            fail_parse(ctx, PARSE_ERR_NOMEM, "out of memory");
            return false;
        }
        pipe_node->data.pipeline.commands = new_cmds;
        pipe_node->data.pipeline.cap = new_cap;
    }
    pipe_node->data.pipeline.commands[pipe_node->data.pipeline.count++] = cmd;
    return true;
}

static ast_node_t *parse_pipeline(parser_ctx_t *ctx) {
    ast_node_t *first = parse_command(ctx);
    if (first == nullptr) {
        return nullptr;
    }

    if (cur_tok(ctx)->type != TOKEN_PIPE) {
        return first;
    }

    ast_node_t *pipe_node = alloc_node(ctx, NODE_PIPELINE);
    if (pipe_node == nullptr || !push_pipeline_cmd(ctx, pipe_node, first)) {
        ast_free(first);
        ast_free(pipe_node);
        return nullptr;
    }

    while (cur_tok(ctx)->type == TOKEN_PIPE) {
        ctx->pos++;
        while (cur_tok(ctx)->type == TOKEN_NEWLINE) {
            ctx->pos++;
        }
        ast_node_t *next_cmd = parse_command(ctx);
        if (next_cmd == nullptr || !push_pipeline_cmd(ctx, pipe_node, next_cmd)) {
            ast_free(next_cmd);
            ast_free(pipe_node);
            return nullptr;
        }
    }

    return pipe_node;
}

static ast_node_t *parse_and_or(parser_ctx_t *ctx) {
    ast_node_t *left = parse_pipeline(ctx);
    if (left == nullptr) {
        return nullptr;
    }

    while (cur_tok(ctx)->type == TOKEN_AND_IF || cur_tok(ctx)->type == TOKEN_OR_IF) {
        and_or_op_t op = (cur_tok(ctx)->type == TOKEN_AND_IF) ? AND_OR_AND : AND_OR_OR;
        ctx->pos++;
        while (cur_tok(ctx)->type == TOKEN_NEWLINE) {
            ctx->pos++;
        }

        ast_node_t *right = parse_pipeline(ctx);
        if (right == nullptr) {
            ast_free(left);
            return nullptr;
        }

        ast_node_t *comb = alloc_node(ctx, NODE_AND_OR);
        if (comb == nullptr) {
            ast_free(left);
            ast_free(right);
            return nullptr;
        }
        comb->data.and_or.op = op;
        comb->data.and_or.left = left;
        comb->data.and_or.right = right;
        left = comb;
    }

    return left;
}

static bool push_list_item(parser_ctx_t *ctx, ast_node_t *list_node,
                           ast_node_t *item_node, bool bg) {
    if (list_node->data.list.count >= list_node->data.list.cap) {
        size_t new_cap = (list_node->data.list.cap == 0)
                             ? INITIAL_CAP
                             : list_node->data.list.cap * 2;
        list_item_t *new_items = realloc(list_node->data.list.items,
                                         new_cap * sizeof(list_item_t));
        if (new_items == nullptr) {
            fail_parse(ctx, PARSE_ERR_NOMEM, "out of memory");
            return false;
        }
        list_node->data.list.items = new_items;
        list_node->data.list.cap = new_cap;
    }
    list_node->data.list.items[list_node->data.list.count++] = (list_item_t){
        .node = item_node,
        .background = bg
    };
    return true;
}

static ast_node_t *parse_list(parser_ctx_t *ctx, bool stop_at_rparen) {
    while (cur_tok(ctx)->type == TOKEN_NEWLINE) {
        ctx->pos++;
    }

    if (!stop_at_rparen && cur_tok(ctx)->type == TOKEN_EOF) {
        return nullptr;
    }

    ast_node_t *first = parse_and_or(ctx);
    if (first == nullptr) {
        return nullptr;
    }

    ast_node_t *list_node = alloc_node(ctx, NODE_LIST);
    if (list_node == nullptr || !push_list_item(ctx, list_node, first, false)) {
        ast_free(first);
        ast_free(list_node);
        return nullptr;
    }

    while (cur_tok(ctx)->type == TOKEN_SEMI ||
           cur_tok(ctx)->type == TOKEN_AMP ||
           cur_tok(ctx)->type == TOKEN_NEWLINE) {
        token_type_t sep = cur_tok(ctx)->type;
        if (sep == TOKEN_AMP) {
            list_node->data.list.items[list_node->data.list.count - 1].background = true;
        }
        ctx->pos++;

        while (cur_tok(ctx)->type == TOKEN_NEWLINE) {
            ctx->pos++;
        }

        if (cur_tok(ctx)->type == TOKEN_SEMI || cur_tok(ctx)->type == TOKEN_AMP) {
            ast_free(list_node);
            return fail_parse(ctx, PARSE_ERR_SYNTAX, "syntax error: unexpected separator");
        }

        if (cur_tok(ctx)->type == TOKEN_EOF ||
            (stop_at_rparen && cur_tok(ctx)->type == TOKEN_RPAREN)) {
            break;
        }

        ast_node_t *next = parse_and_or(ctx);
        if (next == nullptr || !push_list_item(ctx, list_node, next, false)) {
            ast_free(next);
            ast_free(list_node);
            return nullptr;
        }
    }

    if (list_node->data.list.count == 1 && !list_node->data.list.items[0].background) {
        ast_node_t *single = list_node->data.list.items[0].node;
        free(list_node->data.list.items);
        free(list_node);
        return single;
    }

    return list_node;
}

parser_status_t parser_parse(const token_list_t *tokens, ast_node_t **out_root,
                             parser_error_t *out_err) {
    if (tokens == nullptr || out_root == nullptr) {
        return PARSE_ERR_NOMEM;
    }
    *out_root = nullptr;
    if (out_err != nullptr) {
        *out_err = (parser_error_t){ .status = PARSE_OK, .message = "" };
    }

    parser_ctx_t ctx = {
        .tokens = tokens,
        .pos = 0,
        .status = PARSE_OK,
        .out_err = out_err
    };

    ast_node_t *root = parse_list(&ctx, false);
    if (ctx.status != PARSE_OK) {
        ast_free(root);
        return ctx.status;
    }

    if (cur_tok(&ctx)->type != TOKEN_EOF) {
        ast_free(root);
        fail_parse(&ctx, PARSE_ERR_SYNTAX, "syntax error: unexpected token");
        return PARSE_ERR_SYNTAX;
    }

    *out_root = root;
    return PARSE_OK;
}

static void free_redirs(redir_list_t *redirs) {
    for (size_t i = 0; i < redirs->count; ++i) {
        free(redirs->items[i].target);
    }
    free(redirs->items);
}

void ast_free(ast_node_t *node) {
    if (node == nullptr) {
        return;
    }

    switch (node->type) {
        case NODE_SIMPLE:
            for (size_t i = 0; i < node->data.simple.argc; ++i) {
                free(node->data.simple.argv[i]);
            }
            free(node->data.simple.argv);
            free_redirs(&node->data.simple.redirs);
            break;

        case NODE_SUBSHELL:
            ast_free(node->data.subshell.body);
            free_redirs(&node->data.subshell.redirs);
            break;

        case NODE_PIPELINE:
            for (size_t i = 0; i < node->data.pipeline.count; ++i) {
                ast_free(node->data.pipeline.commands[i]);
            }
            free(node->data.pipeline.commands);
            break;

        case NODE_AND_OR:
            ast_free(node->data.and_or.left);
            ast_free(node->data.and_or.right);
            break;

        case NODE_LIST:
            for (size_t i = 0; i < node->data.list.count; ++i) {
                ast_free(node->data.list.items[i].node);
            }
            free(node->data.list.items);
            break;
    }

    free(node);
}

static void dump_indent(FILE *out, int depth) {
    for (int i = 0; i < depth; ++i) {
        fputs("  ", out);
    }
}

static void dump_redirs(const redir_list_t *redirs, FILE *out, int depth) {
    for (size_t i = 0; i < redirs->count; ++i) {
        const char *sym = "<";
        if (redirs->items[i].type == REDIR_OUT) {
            sym = ">";
        } else if (redirs->items[i].type == REDIR_APPEND) {
            sym = ">>";
        }
        dump_indent(out, depth);
        fprintf(out, "REDIR %s %s\n", sym, redirs->items[i].target);
    }
}

static void dump_node(const ast_node_t *node, FILE *out, int depth) {
    if (node == nullptr) {
        return;
    }

    dump_indent(out, depth);
    switch (node->type) {
        case NODE_SIMPLE:
            fputs("SIMPLE", out);
            for (size_t i = 0; i < node->data.simple.argc; ++i) {
                fprintf(out, " [%s]", node->data.simple.argv[i]);
            }
            fputc('\n', out);
            dump_redirs(&node->data.simple.redirs, out, depth + 1);
            break;

        case NODE_SUBSHELL:
            fputs("SUBSHELL\n", out);
            dump_node(node->data.subshell.body, out, depth + 1);
            dump_redirs(&node->data.subshell.redirs, out, depth + 1);
            break;

        case NODE_PIPELINE:
            fputs("PIPELINE\n", out);
            for (size_t i = 0; i < node->data.pipeline.count; ++i) {
                dump_node(node->data.pipeline.commands[i], out, depth + 1);
            }
            break;

        case NODE_AND_OR:
            fprintf(out, "%s\n", node->data.and_or.op == AND_OR_AND ? "AND (&&)" : "OR (||)");
            dump_node(node->data.and_or.left, out, depth + 1);
            dump_node(node->data.and_or.right, out, depth + 1);
            break;

        case NODE_LIST:
            fputs("LIST\n", out);
            for (size_t i = 0; i < node->data.list.count; ++i) {
                dump_indent(out, depth + 1);
                fprintf(out, "ITEM (%s)\n",
                        node->data.list.items[i].background ? "background &" : "sequential ;");
                dump_node(node->data.list.items[i].node, out, depth + 2);
            }
            break;
    }
}

void ast_dump(const ast_node_t *node, FILE *out) {
    dump_node(node, out, 0);
}
