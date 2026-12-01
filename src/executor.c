#include "executor.h"

#include "builtins.h"
#include "jobs.h"
#include "redir.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

typedef struct {
    char *data;
    size_t len;
    size_t cap;
} str_buf_t;

static void sb_append(str_buf_t *sb, const char *s) {
    if (s == nullptr) {
        return;
    }
    size_t slen = strlen(s);
    if (sb->len + slen + 1 > sb->cap) {
        size_t new_cap = (sb->cap == 0) ? 64 : sb->cap * 2;
        while (new_cap < sb->len + slen + 1) {
            new_cap *= 2;
        }
        char *new_data = realloc(sb->data, new_cap);
        if (new_data == nullptr) {
            return;
        }
        sb->data = new_data;
        sb->cap = new_cap;
    }
    memcpy(sb->data + sb->len, s, slen + 1);
    sb->len += slen;
}

static void sb_append_redirs(str_buf_t *sb, const redir_list_t *redirs) {
    for (size_t i = 0; i < redirs->count; ++i) {
        const redir_t *r = &redirs->items[i];
        if (sb->len > 0) {
            sb_append(sb, " ");
        }
        if (r->type == REDIR_IN) {
            sb_append(sb, "< ");
        } else if (r->type == REDIR_OUT) {
            sb_append(sb, "> ");
        } else {
            sb_append(sb, ">> ");
        }
        sb_append(sb, r->target);
    }
}

static void ast_format_rec(const ast_node_t *node, str_buf_t *sb) {
    if (node == nullptr) {
        return;
    }
    switch (node->type) {
    case NODE_SIMPLE:
        for (size_t i = 0; i < node->data.simple.argc; ++i) {
            if (i > 0) {
                sb_append(sb, " ");
            }
            sb_append(sb, node->data.simple.argv[i]);
        }
        sb_append_redirs(sb, &node->data.simple.redirs);
        break;
    case NODE_SUBSHELL:
        sb_append(sb, "( ");
        ast_format_rec(node->data.subshell.body, sb);
        sb_append(sb, " )");
        sb_append_redirs(sb, &node->data.subshell.redirs);
        break;
    case NODE_PIPELINE:
        for (size_t i = 0; i < node->data.pipeline.count; ++i) {
            if (i > 0) {
                sb_append(sb, " | ");
            }
            ast_format_rec(node->data.pipeline.commands[i], sb);
        }
        break;
    case NODE_AND_OR:
        ast_format_rec(node->data.and_or.left, sb);
        sb_append(sb, node->data.and_or.op == AND_OR_AND ? " && " : " || ");
        ast_format_rec(node->data.and_or.right, sb);
        break;
    case NODE_LIST:
        for (size_t i = 0; i < node->data.list.count; ++i) {
            if (i > 0) {
                sb_append(sb, " ");
            }
            ast_format_rec(node->data.list.items[i].node, sb);
            if (node->data.list.items[i].background) {
                sb_append(sb, " &");
            } else if (i + 1 < node->data.list.count) {
                sb_append(sb, ";");
            }
        }
        break;
    }
}

static char *ast_to_string(const ast_node_t *node) {
    str_buf_t sb = { 0 };
    ast_format_rec(node, &sb);
    if (sb.data == nullptr) {
        sb_append(&sb, "");
    }
    return sb.data;
}

static int dup2_retry(int oldfd, int newfd) {
    while (true) {
        int rc = dup2(oldfd, newfd);
        if (rc < 0 && errno == EINTR) {
            continue;
        }
        return rc;
    }
}

static void exec_external_child(char **argv) {
    execvp(argv[0], argv);
    int err = errno;
    const char *cmd = argv[0];

    if (strchr(cmd, '/') != nullptr) {
        if (err == ENOENT || err == ENOTDIR) {
            fprintf(stderr, "mysh: %s: %s\n", cmd, strerror(err));
            _exit(127);
        }
        struct stat st;
        if (stat(cmd, &st) == 0 && S_ISDIR(st.st_mode)) {
            fprintf(stderr, "mysh: %s: Is a directory\n", cmd);
            _exit(126);
        }
        fprintf(stderr, "mysh: %s: %s\n", cmd, strerror(err));
        _exit(126);
    }

    if (err == ENOENT) {
        fprintf(stderr, "mysh: %s: command not found\n", cmd);
        _exit(127);
    }
    fprintf(stderr, "mysh: %s: %s\n", cmd, strerror(err));
    _exit(126);
}

static void exec_node_in_child(const ast_node_t *node, int inherited_status) {
    if (node == nullptr) {
        _exit(inherited_status);
    }

    if (node->type == NODE_SIMPLE) {
        if (!redir_apply(&node->data.simple.redirs)) {
            _exit(1);
        }
        size_t argc = node->data.simple.argc;
        char **argv = node->data.simple.argv;
        if (argc == 0 || argv == nullptr || argv[0] == nullptr) {
            _exit(0);
        }
        if (builtin_is_builtin(argv[0])) {
            shell_state_t sub = { .last_status = inherited_status, .interactive = false };
            int st = builtin_run(argc, argv, &sub);
            jobs_cleanup();
            _exit(sub.should_exit ? sub.exit_code : st);
        }
        exec_external_child(argv);
    }

    if (node->type == NODE_SUBSHELL) {
        if (!redir_apply(&node->data.subshell.redirs)) {
            _exit(1);
        }
        shell_state_t sub = { .last_status = inherited_status, .interactive = false };
        int st = execute_ast(node->data.subshell.body, &sub);
        jobs_cleanup();
        _exit(sub.should_exit ? sub.exit_code : st);
    }

    shell_state_t sub = { .last_status = inherited_status, .interactive = false };
    int st = execute_ast(node, &sub);
    jobs_cleanup();
    _exit(sub.should_exit ? sub.exit_code : st);
}

static int wait_fallback_pids(const pid_t *pids, size_t count) {
    int last_status = 1;
    for (size_t i = 0; i < count; ++i) {
        int wstatus = 0;
        while (waitpid(pids[i], &wstatus, 0) < 0) {
            if (errno == EINTR) {
                continue;
            }
            break;
        }
        if (i + 1 == count) {
            if (WIFEXITED(wstatus)) {
                last_status = WEXITSTATUS(wstatus);
            } else if (WIFSIGNALED(wstatus)) {
                last_status = 128 + WTERMSIG(wstatus);
            }
        }
    }
    return last_status;
}

static int launch_single_child(const ast_node_t *node, shell_state_t *state, bool background) {
    state->exit_warned = false;
    fflush(stdout);
    fflush(stderr);

    pid_t pid = fork();
    if (pid < 0) {
        fprintf(stderr, "mysh: fork: %s\n", strerror(errno));
        state->last_status = 1;
        return 1;
    }
    if (pid == 0) {
        jobs_setup_child_pgid(0, background);
        jobs_reset_child_signals();
        jobs_disable_in_child();
        exec_node_in_child(node, state->last_status);
    }

    jobs_setup_parent_pgid(pid, pid, background);

    char *cmd_str = ast_to_string(node);
    int job_id = jobs_add(pid, &pid, 1, cmd_str, background);
    free(cmd_str);

    if (job_id < 0) {
        int st = wait_fallback_pids(&pid, 1);
        state->last_status = st;
        return st;
    }

    if (background) {
        if (state->interactive) {
            printf("[%d] %d\n", job_id, (int)pid);
            fflush(stdout);
        }
        state->last_status = 0;
        return 0;
    }

    int status = jobs_wait_foreground(job_id);
    state->last_status = status;
    return status;
}

static int exec_simple(const ast_node_t *node, shell_state_t *state, bool background) {
    size_t argc = node->data.simple.argc;
    char **argv = node->data.simple.argv;
    const redir_list_t *redirs = &node->data.simple.redirs;

    if (argc == 0 || argv == nullptr || argv[0] == nullptr) {
        return 0;
    }

    if (!background && builtin_is_builtin(argv[0])) {
        saved_fds_t saved;
        if (!redir_save_fds(redirs, &saved)) {
            state->last_status = 1;
            return 1;
        }
        if (!redir_apply(redirs)) {
            redir_restore_fds(&saved);
            state->last_status = 1;
            return 1;
        }
        int status = builtin_run(argc, argv, state);
        redir_restore_fds(&saved);
        state->last_status = status;
        return status;
    }

    return launch_single_child(node, state, background);
}

static int exec_pipeline(const ast_node_t *node, shell_state_t *state, bool background) {
    size_t count = node->data.pipeline.count;
    if (count == 0) {
        return 0;
    }
    if (count == 1) {
        return exec_simple(node->data.pipeline.commands[0], state, background);
    }

    state->exit_warned = false;
    pid_t *pids = calloc(count, sizeof(pid_t));
    if (pids == nullptr) {
        fprintf(stderr, "mysh: out of memory\n");
        state->last_status = 1;
        return 1;
    }

    int prev_read_fd = -1;
    pid_t pgid = 0;
    size_t spawned = 0;
    bool failed = false;

    fflush(stdout);
    fflush(stderr);

    for (size_t i = 0; i < count; ++i) {
        int pipefd[2] = { -1, -1 };
        if (i + 1 < count) {
            if (pipe(pipefd) < 0) {
                fprintf(stderr, "mysh: pipe: %s\n", strerror(errno));
                failed = true;
                break;
            }
        }

        pid_t pid = fork();
        if (pid < 0) {
            fprintf(stderr, "mysh: fork: %s\n", strerror(errno));
            if (pipefd[0] >= 0) {
                close(pipefd[0]);
            }
            if (pipefd[1] >= 0) {
                close(pipefd[1]);
            }
            failed = true;
            break;
        }

        if (pid == 0) {
            jobs_setup_child_pgid(pgid, background);
            jobs_reset_child_signals();
            jobs_disable_in_child();

            if (prev_read_fd >= 0) {
                if (dup2_retry(prev_read_fd, STDIN_FILENO) < 0) {
                    fprintf(stderr, "mysh: dup2: %s\n", strerror(errno));
                    _exit(1);
                }
                close(prev_read_fd);
            }
            if (pipefd[0] >= 0) {
                close(pipefd[0]);
            }
            if (pipefd[1] >= 0) {
                if (dup2_retry(pipefd[1], STDOUT_FILENO) < 0) {
                    fprintf(stderr, "mysh: dup2: %s\n", strerror(errno));
                    _exit(1);
                }
                close(pipefd[1]);
            }

            free(pids);
            exec_node_in_child(node->data.pipeline.commands[i], state->last_status);
        }

        if (pgid == 0) {
            pgid = pid;
        }
        jobs_setup_parent_pgid(pid, pgid, background);
        pids[spawned++] = pid;

        if (prev_read_fd >= 0) {
            close(prev_read_fd);
            prev_read_fd = -1;
        }
        if (pipefd[1] >= 0) {
            close(pipefd[1]);
        }
        if (pipefd[0] >= 0) {
            prev_read_fd = pipefd[0];
        }
    }

    if (prev_read_fd >= 0) {
        close(prev_read_fd);
    }

    if (failed) {
        wait_fallback_pids(pids, spawned);
        free(pids);
        state->last_status = 1;
        return 1;
    }

    char *cmd_str = ast_to_string(node);
    int job_id = jobs_add(pgid, pids, count, cmd_str, background);
    pid_t last_pid = pids[count - 1];
    free(cmd_str);

    if (job_id < 0) {
        int st = wait_fallback_pids(pids, count);
        free(pids);
        state->last_status = st;
        return st;
    }
    free(pids);

    if (background) {
        if (state->interactive) {
            printf("[%d] %d\n", job_id, (int)last_pid);
            fflush(stdout);
        }
        state->last_status = 0;
        return 0;
    }

    int status = jobs_wait_foreground(job_id);
    state->last_status = status;
    return status;
}

static int exec_node(const ast_node_t *node, shell_state_t *state, bool background);

static int exec_and_or(const ast_node_t *node, shell_state_t *state, bool background) {
    if (background) {
        return launch_single_child(node, state, true);
    }

    int status = exec_node(node->data.and_or.left, state, false);
    if (state->should_exit) {
        return status;
    }

    if (node->data.and_or.op == AND_OR_AND) {
        if (status == 0) {
            status = exec_node(node->data.and_or.right, state, false);
        }
    } else {
        if (status != 0) {
            status = exec_node(node->data.and_or.right, state, false);
        }
    }
    return status;
}

static int exec_list(const ast_node_t *node, shell_state_t *state) {
    int status = state->last_status;
    for (size_t i = 0; i < node->data.list.count; ++i) {
        const list_item_t *item = &node->data.list.items[i];
        status = exec_node(item->node, state, item->background);
        if (state->should_exit) {
            break;
        }
    }
    return status;
}

static int exec_node(const ast_node_t *node, shell_state_t *state, bool background) {
    if (node == nullptr) {
        return state->last_status;
    }

    switch (node->type) {
    case NODE_SIMPLE:
        return exec_simple(node, state, background);
    case NODE_SUBSHELL:
        return launch_single_child(node, state, background);
    case NODE_PIPELINE:
        return exec_pipeline(node, state, background);
    case NODE_AND_OR:
        return exec_and_or(node, state, background);
    case NODE_LIST:
        return exec_list(node, state);
    }
    return 1;
}

int execute_ast(const ast_node_t *node, shell_state_t *state) {
    return exec_node(node, state, false);
}
