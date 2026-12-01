#include "executor.h"
#include "jobs.h"
#include "lexer.h"
#include "parser.h"

#include <errno.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define PROG_NAME "mysh"
#define EXIT_SYNTAX_ERROR 2
#define PROMPT_PRIMARY "mysh$ "
#define PROMPT_SECONDARY "> "

typedef struct {
    bool dump_tokens;
    bool dump_ast;
    bool has_command_str;
    const char *command_str;
    bool interactive;
} shell_config_t;

static bool parse_args(int argc, char **argv, shell_config_t *cfg) {
    *cfg = (shell_config_t){ 0 };

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--dump-tokens") == 0) {
            cfg->dump_tokens = true;
        } else if (strcmp(argv[i], "--dump-ast") == 0) {
            cfg->dump_ast = true;
        } else if (strcmp(argv[i], "-c") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "%s: -c: option requires an argument\n", PROG_NAME);
                return false;
            }
            cfg->has_command_str = true;
            cfg->command_str = argv[++i];
        } else {
            fprintf(stderr, "%s: %s: unsupported argument or option\n", PROG_NAME, argv[i]);
            return false;
        }
    }

    cfg->interactive = !cfg->has_command_str &&
                       !cfg->dump_tokens &&
                       !cfg->dump_ast &&
                       (isatty(STDIN_FILENO) == 1);
    return true;
}

static ssize_t read_line_eintr(char **lineptr, size_t *n, FILE *stream, bool *out_sigint) {
    *out_sigint = false;
    while (true) {
        errno = 0;
        ssize_t ret = getline(lineptr, n, stream);
        if (ret == -1 && errno == EINTR) {
            clearerr(stream);
            if (jobs_consume_sigint()) {
                *out_sigint = true;
                return -2;
            }
            continue;
        }
        return ret;
    }
}

static char *read_logical_command(FILE *stream, bool interactive, bool *out_eof, bool *out_interrupted) {
    *out_eof = false;
    *out_interrupted = false;

    if (interactive) {
        jobs_notify();
        fputs(PROMPT_PRIMARY, stdout);
        fflush(stdout);
    }

    char *accum = nullptr;
    size_t accum_len = 0;
    char *line = nullptr;
    size_t line_cap = 0;

    while (true) {
        bool sigint = false;
        ssize_t nread = read_line_eintr(&line, &line_cap, stream, &sigint);
        if (sigint) {
            *out_interrupted = true;
            if (interactive) {
                fputc('\n', stdout);
                fflush(stdout);
            }
            free(accum);
            free(line);
            return nullptr;
        }
        if (nread < 0) {
            *out_eof = true;
            if (interactive && accum == nullptr) {
                fputc('\n', stdout);
                fflush(stdout);
            }
            break;
        }

        char *new_accum = realloc(accum, accum_len + (size_t)nread + 1);
        if (new_accum == nullptr) {
            fprintf(stderr, "%s: read_logical_command: %s\n", PROG_NAME, strerror(errno));
            free(accum);
            free(line);
            return nullptr;
        }
        accum = new_accum;
        memcpy(accum + accum_len, line, (size_t)nread);
        accum_len += (size_t)nread;
        accum[accum_len] = '\0';

        if (!lexer_needs_line_continuation(accum, interactive)) {
            break;
        }

        if (interactive) {
            fputs(PROMPT_SECONDARY, stdout);
            fflush(stdout);
        }
    }

    free(line);
    return accum;
}

static bool process_input(const char *input, const shell_config_t *cfg, shell_state_t *state) {
    token_list_t tokens = { 0 };
    lexer_error_t lex_err = { 0 };

    if (lexer_tokenize(input, &tokens, &lex_err) != LEX_OK) {
        fprintf(stderr, "%s: %s\n", PROG_NAME, lex_err.message);
        state->last_status = EXIT_SYNTAX_ERROR;
        return cfg->interactive;
    }

    if (cfg->dump_tokens) {
        token_list_dump(&tokens, stdout);
        token_list_free(&tokens);
        return true;
    }

    ast_node_t *ast = nullptr;
    parser_error_t parse_err = { 0 };
    parser_status_t pst = parser_parse(&tokens, &ast, &parse_err);
    token_list_free(&tokens);

    if (pst != PARSE_OK) {
        fprintf(stderr, "%s: %s\n", PROG_NAME, parse_err.message);
        state->last_status = EXIT_SYNTAX_ERROR;
        return cfg->interactive;
    }

    if (cfg->dump_ast) {
        ast_dump(ast, stdout);
        ast_free(ast);
        return true;
    }

    execute_ast(ast, state);
    ast_free(ast);
    return !state->should_exit;
}

int main(int argc, char **argv) {
    shell_config_t cfg;
    if (!parse_args(argc, argv, &cfg)) {
        return EXIT_SYNTAX_ERROR;
    }

    if (!cfg.dump_tokens && !cfg.dump_ast) {
        jobs_init(cfg.interactive);
    }

    shell_state_t state = { .interactive = cfg.interactive };

    if (cfg.has_command_str) {
        process_input(cfg.command_str, &cfg, &state);
        jobs_cleanup();
        return state.should_exit ? state.exit_code : state.last_status;
    }

    while (true) {
        bool eof = false;
        bool interrupted = false;
        char *cmd_line = read_logical_command(stdin, cfg.interactive, &eof, &interrupted);
        if (interrupted) {
            state.exit_warned = false;
            continue;
        }
        if (cmd_line == nullptr) {
            if (eof && cfg.interactive && jobs_has_stopped() && !state.exit_warned) {
                fprintf(stderr, "%s: There are stopped jobs.\n", PROG_NAME);
                state.exit_warned = true;
                clearerr(stdin);
                continue;
            }
            break;
        }

        bool cont = process_input(cmd_line, &cfg, &state);
        free(cmd_line);

        if (!cont || eof) {
            break;
        }
    }

    jobs_cleanup();
    return state.should_exit ? state.exit_code : state.last_status;
}
