#include "jobs.h"

#include <errno.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

typedef enum {
    JOB_RUNNING,
    JOB_STOPPED,
    JOB_DONE
} job_state_t;

typedef struct {
    pid_t pid;
    bool completed;
    bool stopped;
    int status;
} job_proc_t;

typedef struct {
    int id;
    pid_t pgid;
    char *command;
    job_proc_t *procs;
    size_t proc_count;
    job_state_t state;
    bool background;
    bool notified;
    uint64_t order;
} job_t;

static job_t *g_jobs = nullptr;
static size_t g_job_count = 0;
static size_t g_job_cap = 0;
static uint64_t g_order_counter = 0;
static bool g_interactive = false;
static pid_t g_shell_pgid = 0;
static int g_shell_tty = STDIN_FILENO;
static volatile sig_atomic_t g_sigchld_flag = 0;
static volatile sig_atomic_t g_sigint_flag = 0;

static void sigchld_handler(int sig) {
    (void)sig;
    int saved_errno = errno;
    g_sigchld_flag = 1;
    errno = saved_errno;
}

static void sigint_handler(int sig) {
    (void)sig;
    int saved_errno = errno;
    g_sigint_flag = 1;
    errno = saved_errno;
}

static void set_signal_action(int sig, void (*handler)(int), int flags) {
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = handler;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = flags;
    sigaction(sig, &sa, nullptr);
}

static int status_to_exit_code(int wstatus) {
    if (WIFEXITED(wstatus)) {
        return WEXITSTATUS(wstatus);
    }
    if (WIFSIGNALED(wstatus)) {
        return 128 + WTERMSIG(wstatus);
    }
    if (WIFSTOPPED(wstatus)) {
        return 128 + WSTOPSIG(wstatus);
    }
    return 1;
}

static char *dup_str(const char *s) {
    const char *src = (s != nullptr) ? s : "";
    size_t len = strlen(src);
    char *copy = malloc(len + 1);
    if (copy == nullptr) {
        return nullptr;
    }
    memcpy(copy, src, len + 1);
    return copy;
}

static void free_job_fields(job_t *job) {
    free(job->command);
    free(job->procs);
    job->command = nullptr;
    job->procs = nullptr;
    job->proc_count = 0;
}

static void remove_job_at(size_t idx) {
    free_job_fields(&g_jobs[idx]);
    for (size_t i = idx + 1; i < g_job_count; ++i) {
        g_jobs[i - 1] = g_jobs[i];
    }
    g_job_count--;
}

static int find_job_index_by_id(int id) {
    for (size_t i = 0; i < g_job_count; ++i) {
        if (g_jobs[i].id == id) {
            return (int)i;
        }
    }
    return -1;
}

static bool job_id_in_use(int id) {
    return find_job_index_by_id(id) >= 0;
}

static int next_available_job_id(void) {
    int id = 1;
    while (job_id_in_use(id)) {
        id++;
    }
    return id;
}

static bool job_is_completed(const job_t *job) {
    for (size_t i = 0; i < job->proc_count; ++i) {
        if (!job->procs[i].completed) {
            return false;
        }
    }
    return true;
}

static bool job_is_stopped(const job_t *job) {
    bool any_stopped = false;
    for (size_t i = 0; i < job->proc_count; ++i) {
        if (!job->procs[i].completed && !job->procs[i].stopped) {
            return false;
        }
        if (!job->procs[i].completed && job->procs[i].stopped) {
            any_stopped = true;
        }
    }
    return any_stopped;
}

static void update_job_state(job_t *job) {
    if (job_is_completed(job)) {
        if (job->state != JOB_DONE) {
            job->state = JOB_DONE;
            job->notified = false;
        }
    } else if (job_is_stopped(job)) {
        if (job->state != JOB_STOPPED) {
            job->state = JOB_STOPPED;
            job->notified = false;
            job->order = ++g_order_counter;
        }
    } else {
        job->state = JOB_RUNNING;
    }
}

static void mark_process_status(pid_t pid, int wstatus) {
    if (pid <= 0) {
        return;
    }
    for (size_t i = 0; i < g_job_count; ++i) {
        job_t *job = &g_jobs[i];
        for (size_t j = 0; j < job->proc_count; ++j) {
            if (job->procs[j].pid == pid) {
                job->procs[j].status = wstatus;
                if (WIFSTOPPED(wstatus)) {
                    job->procs[j].stopped = true;
                } else if (WIFCONTINUED(wstatus)) {
                    job->procs[j].stopped = false;
                } else {
                    job->procs[j].completed = true;
                    job->procs[j].stopped = false;
                }
                update_job_state(job);
                return;
            }
        }
    }
}

static void compute_markers(int *out_plus_id, int *out_minus_id) {
    int plus_id = -1;
    int minus_id = -1;
    int plus_prio = -1;
    int minus_prio = -1;
    uint64_t plus_order = 0;
    uint64_t minus_order = 0;

    for (size_t i = 0; i < g_job_count; ++i) {
        const job_t *job = &g_jobs[i];
        int prio = (job->state == JOB_STOPPED) ? 2 : (job->state == JOB_RUNNING ? 1 : 0);
        if (prio > plus_prio || (prio == plus_prio && job->order > plus_order)) {
            minus_id = plus_id;
            minus_prio = plus_prio;
            minus_order = plus_order;
            plus_id = job->id;
            plus_prio = prio;
            plus_order = job->order;
        } else if (prio > minus_prio || (prio == minus_prio && job->order > minus_order)) {
            minus_id = job->id;
            minus_prio = prio;
            minus_order = job->order;
        }
    }

    *out_plus_id = plus_id;
    *out_minus_id = minus_id;
}

static char job_marker(int job_id, int plus_id, int minus_id) {
    if (job_id == plus_id) {
        return '+';
    }
    if (job_id == minus_id) {
        return '-';
    }
    return ' ';
}

static const char *job_state_label(const job_t *job) {
    if (job->state == JOB_RUNNING) {
        return "Running";
    }
    if (job->state == JOB_STOPPED) {
        return "Stopped";
    }
    return "Done";
}

static void print_job_line(const job_t *job, char marker, FILE *out) {
    const char *suffix = (job->state == JOB_RUNNING && job->background) ? " &" : "";
    fprintf(out, "[%d]%c  %-23s %s%s\n",
            job->id, marker, job_state_label(job), job->command, suffix);
    fflush(out);
}

static int resolve_job_spec(const char *spec) {
    int plus_id = -1;
    int minus_id = -1;
    compute_markers(&plus_id, &minus_id);

    if (spec == nullptr || strcmp(spec, "%+") == 0 || strcmp(spec, "%%") == 0) {
        return (plus_id >= 0) ? find_job_index_by_id(plus_id) : -1;
    }
    if (strcmp(spec, "%-") == 0) {
        return (minus_id >= 0) ? find_job_index_by_id(minus_id) : -1;
    }
    if (spec[0] != '%' || spec[1] == '\0') {
        return -1;
    }

    errno = 0;
    char *end = nullptr;
    long val = strtol(spec + 1, &end, 10);
    if (errno != 0 || end == spec + 1 || *end != '\0' || val <= 0 || val > 1000000) {
        return -1;
    }
    return find_job_index_by_id((int)val);
}

static void insert_sorted_job(job_t job) {
    if (g_job_count >= g_job_cap) {
        size_t new_cap = (g_job_cap == 0) ? 8 : g_job_cap * 2;
        job_t *new_jobs = realloc(g_jobs, new_cap * sizeof(job_t));
        if (new_jobs == nullptr) {
            free_job_fields(&job);
            return;
        }
        g_jobs = new_jobs;
        g_job_cap = new_cap;
    }

    size_t pos = g_job_count;
    while (pos > 0 && g_jobs[pos - 1].id > job.id) {
        g_jobs[pos] = g_jobs[pos - 1];
        pos--;
    }
    g_jobs[pos] = job;
    g_job_count++;
}

void jobs_init(bool interactive) {
    g_interactive = interactive;
    g_shell_tty = STDIN_FILENO;
    g_shell_pgid = getpid();

    set_signal_action(SIGCHLD, sigchld_handler, SA_RESTART);

    if (!g_interactive) {
        return;
    }

    while (true) {
        pid_t fg_pgid = tcgetpgrp(g_shell_tty);
        g_shell_pgid = getpgrp();
        if (fg_pgid < 0 || fg_pgid == g_shell_pgid) {
            break;
        }
        kill(-g_shell_pgid, SIGTTIN);
    }

    set_signal_action(SIGINT, sigint_handler, 0);
    set_signal_action(SIGQUIT, SIG_IGN, 0);
    set_signal_action(SIGTSTP, SIG_IGN, 0);
    set_signal_action(SIGTTIN, SIG_IGN, 0);
    set_signal_action(SIGTTOU, SIG_IGN, 0);

    g_shell_pgid = getpid();
    if (setpgid(g_shell_pgid, g_shell_pgid) < 0 && errno != EPERM) {
        fprintf(stderr, "mysh: setpgid: %s\n", strerror(errno));
    }
    tcsetpgrp(g_shell_tty, g_shell_pgid);
}

void jobs_disable_in_child(void) {
    for (size_t i = 0; i < g_job_count; ++i) {
        free_job_fields(&g_jobs[i]);
    }
    free(g_jobs);
    g_jobs = nullptr;
    g_job_count = 0;
    g_job_cap = 0;
    g_interactive = false;
    g_sigchld_flag = 0;
    g_sigint_flag = 0;
}

void jobs_reset_child_signals(void) {
    set_signal_action(SIGINT, SIG_DFL, 0);
    set_signal_action(SIGQUIT, SIG_DFL, 0);
    set_signal_action(SIGTSTP, SIG_DFL, 0);
    set_signal_action(SIGTTIN, SIG_DFL, 0);
    set_signal_action(SIGTTOU, SIG_DFL, 0);
    set_signal_action(SIGCHLD, SIG_DFL, 0);
}

void jobs_setup_child_pgid(pid_t pgid, bool background) {
    if (!g_interactive && !background) {
        return;
    }
    pid_t pid = getpid();
    pid_t target_pgid = (pgid == 0) ? pid : pgid;
    setpgid(pid, target_pgid);
    if (g_interactive && !background) {
        tcsetpgrp(g_shell_tty, target_pgid);
    }
}

void jobs_setup_parent_pgid(pid_t pid, pid_t pgid, bool background) {
    if (!g_interactive && !background) {
        return;
    }
    pid_t target_pgid = (pgid == 0) ? pid : pgid;
    setpgid(pid, target_pgid);
}

bool jobs_consume_sigint(void) {
    if (g_sigint_flag) {
        g_sigint_flag = 0;
        return true;
    }
    return false;
}

int jobs_add(pid_t pgid, const pid_t *pids, size_t count, const char *command, bool background) {
    if (pids == nullptr || count == 0) {
        return -1;
    }

    job_proc_t *procs = calloc(count, sizeof(job_proc_t));
    if (procs == nullptr) {
        return -1;
    }
    for (size_t i = 0; i < count; ++i) {
        procs[i].pid = pids[i];
    }

    char *cmd_copy = dup_str(command);
    if (cmd_copy == nullptr) {
        free(procs);
        return -1;
    }

    int id = next_available_job_id();
    job_t job = {
        .id = id,
        .pgid = pgid,
        .command = cmd_copy,
        .procs = procs,
        .proc_count = count,
        .state = JOB_RUNNING,
        .background = background,
        .notified = false,
        .order = ++g_order_counter
    };
    insert_sorted_job(job);
    return id;
}

void jobs_reap(void) {
    g_sigchld_flag = 0;
    while (true) {
        int wstatus = 0;
        pid_t pid = waitpid(-1, &wstatus, WNOHANG | WUNTRACED | WCONTINUED);
        if (pid > 0) {
            mark_process_status(pid, wstatus);
            continue;
        }
        if (pid < 0 && errno == EINTR) {
            continue;
        }
        break;
    }
}

void jobs_notify(void) {
    jobs_reap();
    int plus_id = -1;
    int minus_id = -1;
    compute_markers(&plus_id, &minus_id);

    size_t i = 0;
    while (i < g_job_count) {
        job_t *job = &g_jobs[i];
        if (job->state == JOB_DONE) {
            if (g_interactive) {
                print_job_line(job, job_marker(job->id, plus_id, minus_id), stdout);
            }
            remove_job_at(i);
            continue;
        }
        if (job->state == JOB_STOPPED && !job->notified) {
            if (g_interactive) {
                print_job_line(job, job_marker(job->id, plus_id, minus_id), stdout);
            }
            job->notified = true;
        }
        i++;
    }
}

int jobs_wait_foreground(int job_id) {
    int idx = find_job_index_by_id(job_id);
    if (idx < 0) {
        return 1;
    }

    if (g_interactive) {
        tcsetpgrp(g_shell_tty, g_jobs[idx].pgid);
    }

    while (true) {
        idx = find_job_index_by_id(job_id);
        if (idx < 0) {
            break;
        }
        if (job_is_completed(&g_jobs[idx]) || job_is_stopped(&g_jobs[idx])) {
            break;
        }

        int wstatus = 0;
        pid_t pid = waitpid(-1, &wstatus, WUNTRACED);
        if (pid > 0) {
            mark_process_status(pid, wstatus);
            continue;
        }
        if (pid < 0 && errno == EINTR) {
            continue;
        }
        break;
    }

    if (g_interactive) {
        tcsetpgrp(g_shell_tty, g_shell_pgid);
    }

    idx = find_job_index_by_id(job_id);
    if (idx < 0) {
        return 1;
    }

    job_t *job = &g_jobs[idx];
    if (job_is_completed(job)) {
        int last_raw = job->procs[job->proc_count - 1].status;
        int code = status_to_exit_code(last_raw);
        if (g_interactive && WIFSIGNALED(last_raw) && WTERMSIG(last_raw) == SIGINT) {
            fputc('\n', stdout);
            fflush(stdout);
        }
        remove_job_at((size_t)idx);
        return code;
    }

    job->state = JOB_STOPPED;
    job->notified = true;
    job->order = ++g_order_counter;
    int stop_sig = SIGTSTP;
    for (size_t j = 0; j < job->proc_count; ++j) {
        if (!job->procs[j].completed && job->procs[j].stopped && WIFSTOPPED(job->procs[j].status)) {
            stop_sig = WSTOPSIG(job->procs[j].status);
            break;
        }
    }

    if (g_interactive) {
        int plus_id = -1;
        int minus_id = -1;
        compute_markers(&plus_id, &minus_id);
        fputc('\n', stdout);
        print_job_line(job, job_marker(job->id, plus_id, minus_id), stdout);
    }
    return 128 + stop_sig;
}

bool jobs_has_stopped(void) {
    jobs_reap();
    for (size_t i = 0; i < g_job_count; ++i) {
        if (g_jobs[i].state == JOB_STOPPED) {
            return true;
        }
    }
    return false;
}

void jobs_print_all(void) {
    jobs_reap();
    int plus_id = -1;
    int minus_id = -1;
    compute_markers(&plus_id, &minus_id);

    size_t i = 0;
    while (i < g_job_count) {
        print_job_line(&g_jobs[i], job_marker(g_jobs[i].id, plus_id, minus_id), stdout);
        if (g_jobs[i].state == JOB_DONE) {
            remove_job_at(i);
            continue;
        }
        i++;
    }
}

int jobs_fg(const char *spec) {
    if (!g_interactive) {
        fprintf(stderr, "mysh: fg: no job control\n");
        return 1;
    }
    jobs_reap();
    int idx = resolve_job_spec(spec);
    if (idx < 0) {
        fprintf(stderr, "mysh: fg: %s: no such job\n", spec != nullptr ? spec : "current");
        return 1;
    }

    job_t *job = &g_jobs[idx];
    int job_id = job->id;
    printf("%s\n", job->command);
    fflush(stdout);

    job->background = false;
    job->state = JOB_RUNNING;
    job->notified = false;
    for (size_t j = 0; j < job->proc_count; ++j) {
        if (!job->procs[j].completed) {
            job->procs[j].stopped = false;
        }
    }

    tcsetpgrp(g_shell_tty, job->pgid);
    if (kill(-job->pgid, SIGCONT) < 0 && errno != ESRCH) {
        fprintf(stderr, "mysh: fg: kill: %s\n", strerror(errno));
        tcsetpgrp(g_shell_tty, g_shell_pgid);
        return 1;
    }

    return jobs_wait_foreground(job_id);
}

int jobs_bg(const char *spec) {
    if (!g_interactive) {
        fprintf(stderr, "mysh: bg: no job control\n");
        return 1;
    }
    jobs_reap();
    int idx = resolve_job_spec(spec);
    if (idx < 0) {
        fprintf(stderr, "mysh: bg: %s: no such job\n", spec != nullptr ? spec : "current");
        return 1;
    }

    job_t *job = &g_jobs[idx];
    if (job->state == JOB_RUNNING) {
        fprintf(stderr, "mysh: bg: job %d already in background\n", job->id);
        return 0;
    }

    job->background = true;
    job->state = JOB_RUNNING;
    job->notified = false;
    job->order = ++g_order_counter;
    for (size_t j = 0; j < job->proc_count; ++j) {
        if (!job->procs[j].completed) {
            job->procs[j].stopped = false;
        }
    }

    int plus_id = -1;
    int minus_id = -1;
    compute_markers(&plus_id, &minus_id);
    printf("[%d]%c %s &\n", job->id, job_marker(job->id, plus_id, minus_id), job->command);
    fflush(stdout);

    if (kill(-job->pgid, SIGCONT) < 0 && errno != ESRCH) {
        fprintf(stderr, "mysh: bg: kill: %s\n", strerror(errno));
        return 1;
    }
    return 0;
}

int jobs_kill_spec(const char *spec, int sig) {
    jobs_reap();
    int idx = resolve_job_spec(spec);
    if (idx < 0) {
        fprintf(stderr, "mysh: kill: %s: no such job\n", spec);
        return 1;
    }
    job_t *job = &g_jobs[idx];
    if (kill(-job->pgid, sig) < 0) {
        fprintf(stderr, "mysh: kill: %s: %s\n", spec, strerror(errno));
        return 1;
    }
    if (sig == SIGCONT && job->state == JOB_STOPPED) {
        job->state = JOB_RUNNING;
        for (size_t j = 0; j < job->proc_count; ++j) {
            if (!job->procs[j].completed) {
                job->procs[j].stopped = false;
            }
        }
    }
    return 0;
}

static bool has_running_jobs(void) {
    for (size_t i = 0; i < g_job_count; ++i) {
        if (g_jobs[i].state == JOB_RUNNING) {
            return true;
        }
    }
    return false;
}

int jobs_wait_all(void) {
    jobs_reap();
    while (has_running_jobs()) {
        int wstatus = 0;
        pid_t pid = waitpid(-1, &wstatus, WUNTRACED);
        if (pid > 0) {
            mark_process_status(pid, wstatus);
            continue;
        }
        if (pid < 0 && errno == EINTR) {
            if (jobs_consume_sigint()) {
                return 128 + SIGINT;
            }
            continue;
        }
        break;
    }

    size_t i = 0;
    while (i < g_job_count) {
        if (g_jobs[i].state == JOB_DONE) {
            remove_job_at(i);
            continue;
        }
        i++;
    }
    return 0;
}

static int find_job_index_by_pid(pid_t target_pid, size_t *out_proc_idx) {
    for (size_t i = 0; i < g_job_count; ++i) {
        for (size_t j = 0; j < g_jobs[i].proc_count; ++j) {
            if (g_jobs[i].procs[j].pid == target_pid) {
                if (out_proc_idx != nullptr) {
                    *out_proc_idx = j;
                }
                return (int)i;
            }
        }
    }
    return -1;
}

int jobs_wait_target(const char *target) {
    jobs_reap();
    if (target == nullptr) {
        return jobs_wait_all();
    }

    if (target[0] == '%') {
        int idx = resolve_job_spec(target);
        if (idx < 0) {
            fprintf(stderr, "mysh: wait: %s: no such job\n", target);
            return 127;
        }
        int job_id = g_jobs[idx].id;
        while (true) {
            idx = find_job_index_by_id(job_id);
            if (idx < 0) {
                return 127;
            }
            if (g_jobs[idx].state == JOB_DONE || g_jobs[idx].state == JOB_STOPPED) {
                break;
            }
            int wstatus = 0;
            pid_t pid = waitpid(-1, &wstatus, WUNTRACED);
            if (pid > 0) {
                mark_process_status(pid, wstatus);
                continue;
            }
            if (pid < 0 && errno == EINTR) {
                if (jobs_consume_sigint()) {
                    return 128 + SIGINT;
                }
                continue;
            }
            break;
        }
        idx = find_job_index_by_id(job_id);
        if (idx < 0) {
            return 127;
        }
        job_t *job = &g_jobs[idx];
        int code = status_to_exit_code(job->procs[job->proc_count - 1].status);
        if (job->state == JOB_DONE) {
            remove_job_at((size_t)idx);
        }
        return code;
    }

    errno = 0;
    char *end = nullptr;
    long val = strtol(target, &end, 10);
    if (errno != 0 || end == target || *end != '\0' || val <= 0) {
        fprintf(stderr, "mysh: wait: %s: not a pid or valid job spec\n", target);
        return 2;
    }

    pid_t target_pid = (pid_t)val;
    size_t proc_idx = 0;
    int idx = find_job_index_by_pid(target_pid, &proc_idx);
    if (idx < 0) {
        fprintf(stderr, "mysh: wait: pid %ld is not a child of this shell\n", val);
        return 127;
    }

    while (true) {
        idx = find_job_index_by_pid(target_pid, &proc_idx);
        if (idx < 0) {
            return 127;
        }
        if (g_jobs[idx].procs[proc_idx].completed || g_jobs[idx].procs[proc_idx].stopped) {
            break;
        }
        int wstatus = 0;
        pid_t pid = waitpid(-1, &wstatus, WUNTRACED);
        if (pid > 0) {
            mark_process_status(pid, wstatus);
            continue;
        }
        if (pid < 0 && errno == EINTR) {
            if (jobs_consume_sigint()) {
                return 128 + SIGINT;
            }
            continue;
        }
        break;
    }

    idx = find_job_index_by_pid(target_pid, &proc_idx);
    if (idx < 0) {
        return 127;
    }
    int code = status_to_exit_code(g_jobs[idx].procs[proc_idx].status);
    if (g_jobs[idx].state == JOB_DONE) {
        remove_job_at((size_t)idx);
    }
    return code;
}

void jobs_cleanup(void) {
    jobs_reap();
    for (size_t i = 0; i < g_job_count; ++i) {
        free_job_fields(&g_jobs[i]);
    }
    free(g_jobs);
    g_jobs = nullptr;
    g_job_count = 0;
    g_job_cap = 0;
}
