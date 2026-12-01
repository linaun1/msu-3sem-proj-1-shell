#ifndef MYSH_REDIR_H
#define MYSH_REDIR_H

#include "parser.h"

#include <stdbool.h>

typedef struct {
    int saved_stdin;
    int saved_stdout;
} saved_fds_t;

bool redir_save_fds(const redir_list_t *redirs, saved_fds_t *saved);
bool redir_apply(const redir_list_t *redirs);
void redir_restore_fds(saved_fds_t *saved);

#endif
