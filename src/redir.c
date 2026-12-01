#include "redir.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int open_retry(const char *path, int flags, mode_t mode) {
    while (true) {
        int fd = (flags & O_CREAT) ? open(path, flags, mode) : open(path, flags);
        if (fd < 0 && errno == EINTR) {
            continue;
        }
        return fd;
    }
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

bool redir_save_fds(const redir_list_t *redirs, saved_fds_t *saved) {
    saved->saved_stdin = -1;
    saved->saved_stdout = -1;
    if (redirs == nullptr || redirs->count == 0) {
        return true;
    }

    bool need_in = false;
    bool need_out = false;
    for (size_t i = 0; i < redirs->count; ++i) {
        if (redirs->items[i].type == REDIR_IN) {
            need_in = true;
        } else {
            need_out = true;
        }
    }

    if (need_in) {
        saved->saved_stdin = fcntl(STDIN_FILENO, F_DUPFD_CLOEXEC, 3);
        if (saved->saved_stdin < 0) {
            fprintf(stderr, "mysh: dup stdin: %s\n", strerror(errno));
            return false;
        }
    }
    if (need_out) {
        saved->saved_stdout = fcntl(STDOUT_FILENO, F_DUPFD_CLOEXEC, 3);
        if (saved->saved_stdout < 0) {
            fprintf(stderr, "mysh: dup stdout: %s\n", strerror(errno));
            if (saved->saved_stdin >= 0) {
                close(saved->saved_stdin);
                saved->saved_stdin = -1;
            }
            return false;
        }
    }
    return true;
}

bool redir_apply(const redir_list_t *redirs) {
    if (redirs == nullptr || redirs->count == 0) {
        return true;
    }
    fflush(stdout);

    for (size_t i = 0; i < redirs->count; ++i) {
        const redir_t *r = &redirs->items[i];
        int fd = -1;
        int target_fd = STDOUT_FILENO;

        if (r->type == REDIR_IN) {
            fd = open_retry(r->target, O_RDONLY, 0);
            target_fd = STDIN_FILENO;
        } else if (r->type == REDIR_OUT) {
            fd = open_retry(r->target, O_WRONLY | O_CREAT | O_TRUNC, 0666);
            target_fd = STDOUT_FILENO;
        } else {
            fd = open_retry(r->target, O_WRONLY | O_CREAT | O_APPEND, 0666);
            target_fd = STDOUT_FILENO;
        }

        if (fd < 0) {
            fprintf(stderr, "mysh: %s: %s\n", r->target, strerror(errno));
            return false;
        }

        if (fd != target_fd) {
            if (dup2_retry(fd, target_fd) < 0) {
                int err = errno;
                close(fd);
                fprintf(stderr, "mysh: dup2: %s\n", strerror(err));
                return false;
            }
            close(fd);
        }
    }
    return true;
}

void redir_restore_fds(saved_fds_t *saved) {
    if (saved == nullptr) {
        return;
    }
    fflush(stdout);
    if (saved->saved_stdin >= 0) {
        dup2_retry(saved->saved_stdin, STDIN_FILENO);
        close(saved->saved_stdin);
        saved->saved_stdin = -1;
    }
    if (saved->saved_stdout >= 0) {
        dup2_retry(saved->saved_stdout, STDOUT_FILENO);
        close(saved->saved_stdout);
        saved->saved_stdout = -1;
    }
}
