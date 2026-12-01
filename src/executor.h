#ifndef MYSH_EXECUTOR_H
#define MYSH_EXECUTOR_H

#include "parser.h"

#include <stdbool.h>

typedef struct {
    int last_status;
    bool should_exit;
    int exit_code;
    bool interactive;
    bool exit_warned;
} shell_state_t;

int execute_ast(const ast_node_t *node, shell_state_t *state);

#endif
