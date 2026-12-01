#ifndef MYSH_JOBS_H
#define MYSH_JOBS_H

#include <stdbool.h>
#include <stddef.h>
#include <sys/types.h>

void jobs_init(bool interactive);
void jobs_disable_in_child(void);
void jobs_reset_child_signals(void);
void jobs_setup_child_pgid(pid_t pgid, bool background);
void jobs_setup_parent_pgid(pid_t pid, pid_t pgid, bool background);
bool jobs_consume_sigint(void);

int jobs_add(pid_t pgid, const pid_t *pids, size_t count, const char *command, bool background);
int jobs_wait_foreground(int job_id);
void jobs_reap(void);
void jobs_notify(void);
bool jobs_has_stopped(void);
void jobs_print_all(void);
int jobs_fg(const char *spec);
int jobs_bg(const char *spec);
int jobs_kill_spec(const char *spec, int sig);
int jobs_wait_all(void);
int jobs_wait_target(const char *target);
void jobs_cleanup(void);

#endif
