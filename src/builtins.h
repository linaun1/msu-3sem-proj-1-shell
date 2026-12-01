#ifndef MYSH_BUILTINS_H
#define MYSH_BUILTINS_H

#include "executor.h"

#include <stdbool.h>
#include <stddef.h>

bool builtin_is_builtin(const char *name);
int builtin_run(size_t argc, char **argv, shell_state_t *state);

#endif
