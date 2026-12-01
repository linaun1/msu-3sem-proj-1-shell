#include "builtins.h"

#include "jobs.h"

#include <ctype.h>
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static char *get_cwd_alloc(void) {
    size_t cap = 256;
    char *buf = malloc(cap);
    if (buf == nullptr) {
        return nullptr;
    }

    while (getcwd(buf, cap) == nullptr) {
        if (errno != ERANGE) {
            free(buf);
            return nullptr;
        }
        size_t new_cap = cap * 2;
        char *new_buf = realloc(buf, new_cap);
        if (new_buf == nullptr) {
            free(buf);
            return nullptr;
        }
        buf = new_buf;
        cap = new_cap;
    }
    return buf;
}

static bool parse_long_long(const char *str, long long *out_val) {
    if (str == nullptr) {
        return false;
    }
    const char *p = str;
    while (isspace((unsigned char)*p)) {
        p++;
    }
    if (*p == '\0') {
        return false;
    }
    errno = 0;
    char *end = nullptr;
    long long val = strtoll(p, &end, 10);
    if (end == p || errno == ERANGE) {
        return false;
    }
    while (isspace((unsigned char)*end)) {
        end++;
    }
    if (*end != '\0') {
        return false;
    }
    *out_val = val;
    return true;
}

static bool eq_ci(const char *a, const char *b) {
    while (*a != '\0' && *b != '\0') {
        if (toupper((unsigned char)*a) != toupper((unsigned char)*b)) {
            return false;
        }
        a++;
        b++;
    }
    return *a == '\0' && *b == '\0';
}

static bool parse_signal_spec(const char *spec, int *out_sig) {
    if (spec == nullptr || spec[0] == '\0') {
        return false;
    }

    long long num = 0;
    if (parse_long_long(spec, &num)) {
        if (num < 0 || num > 64) {
            return false;
        }
        *out_sig = (int)num;
        return true;
    }

    const char *name = spec;
    if (toupper((unsigned char)name[0]) == 'S' &&
        toupper((unsigned char)name[1]) == 'I' &&
        toupper((unsigned char)name[2]) == 'G') {
        name += 3;
    }

    static const struct {
        const char *name;
        int sig;
    } sig_table[] = {
        { "HUP",  SIGHUP },
        { "INT",  SIGINT },
        { "QUIT", SIGQUIT },
        { "ILL",  SIGILL },
        { "ABRT", SIGABRT },
        { "FPE",  SIGFPE },
        { "KILL", SIGKILL },
        { "SEGV", SIGSEGV },
        { "PIPE", SIGPIPE },
        { "ALRM", SIGALRM },
        { "TERM", SIGTERM },
        { "USR1", SIGUSR1 },
        { "USR2", SIGUSR2 },
        { "CHLD", SIGCHLD },
        { "CONT", SIGCONT },
        { "STOP", SIGSTOP },
        { "TSTP", SIGTSTP },
        { "TTIN", SIGTTIN },
        { "TTOU", SIGTTOU }
    };

    for (size_t i = 0; i < sizeof(sig_table) / sizeof(sig_table[0]); ++i) {
        if (eq_ci(name, sig_table[i].name)) {
            *out_sig = sig_table[i].sig;
            return true;
        }
    }
    return false;
}

static int builtin_cd(size_t argc, char **argv) {
    if (argc > 2) {
        fprintf(stderr, "mysh: cd: too many arguments\n");
        return 1;
    }

    const char *target = nullptr;
    if (argc == 1) {
        target = getenv("HOME");
        if (target == nullptr || target[0] == '\0') {
            fprintf(stderr, "mysh: cd: HOME not set\n");
            return 1;
        }
    } else if (strcmp(argv[1], "-") == 0) {
        fprintf(stderr, "mysh: cd: -: unsupported option\n");
        return 1;
    } else {
        target = argv[1];
    }

    char *old_cwd = get_cwd_alloc();
    if (chdir(target) != 0) {
        fprintf(stderr, "mysh: cd: %s: %s\n", target, strerror(errno));
        free(old_cwd);
        return 1;
    }

    if (old_cwd != nullptr) {
        setenv("OLDPWD", old_cwd, 1);
        free(old_cwd);
    }

    char *new_cwd = get_cwd_alloc();
    if (new_cwd != nullptr) {
        setenv("PWD", new_cwd, 1);
        free(new_cwd);
    }
    return 0;
}

static int builtin_pwd(size_t argc, char **argv) {
    if (argc > 1 && argv[1][0] == '-') {
        fprintf(stderr, "mysh: pwd: %s: unsupported option\n", argv[1]);
        return 2;
    }

    char *cwd = get_cwd_alloc();
    if (cwd == nullptr) {
        fprintf(stderr, "mysh: pwd: %s\n", strerror(errno));
        return 1;
    }
    printf("%s\n", cwd);
    fflush(stdout);
    free(cwd);

    if (ferror(stdout)) {
        clearerr(stdout);
        return 1;
    }
    return 0;
}

static int builtin_echo(size_t argc, char **argv) {
    bool newline = true;
    size_t i = 1;
    while (i < argc && strcmp(argv[i], "-n") == 0) {
        newline = false;
        i++;
    }

    bool first = true;
    for (; i < argc; ++i) {
        if (!first) {
            fputc(' ', stdout);
        }
        fputs(argv[i], stdout);
        first = false;
    }
    if (newline) {
        fputc('\n', stdout);
    }
    fflush(stdout);

    if (ferror(stdout)) {
        clearerr(stdout);
        return 1;
    }
    return 0;
}

static int builtin_help(void) {
    fputs("mysh - POSIX-compatible command interpreter\n"
          "Built-in commands:\n"
          "  cd [dir]                       Change working directory\n"
          "  pwd                            Print current working directory\n"
          "  echo [-n] [args...]            Print arguments to stdout\n"
          "  help                           Display this help message\n"
          "  exit [code]                    Exit the shell\n"
          "  jobs                           List active jobs\n"
          "  fg [%n|%+|%-]                  Move job to foreground\n"
          "  bg [%n|%+|%-]                  Resume stopped job in background\n"
          "  kill [-s SIG | -SIG] target... Send signal to process or job\n"
          "  wait [pid | %n]...             Wait for background jobs\n"
          "Operators & redirections:\n"
          "  <, >, >>                       Input/output/append redirection\n"
          "  |, &&, ||, ;, &                Pipelines, logical lists, background jobs\n"
          "  ( list )                       Subshell execution\n",
          stdout);
    fflush(stdout);
    if (ferror(stdout)) {
        clearerr(stdout);
        return 1;
    }
    return 0;
}

static int builtin_exit(size_t argc, char **argv, shell_state_t *state) {
    if (state->interactive && jobs_has_stopped() && !state->exit_warned) {
        fprintf(stderr, "mysh: There are stopped jobs.\n");
        state->exit_warned = true;
        return 1;
    }

    if (argc == 1) {
        int code = state->last_status & 0xFF;
        state->should_exit = true;
        state->exit_code = code;
        return code;
    }

    long long val = 0;
    if (!parse_long_long(argv[1], &val)) {
        fprintf(stderr, "mysh: exit: %s: numeric argument required\n", argv[1]);
        state->should_exit = true;
        state->exit_code = 2;
        return 2;
    }

    if (argc > 2) {
        fprintf(stderr, "mysh: exit: too many arguments\n");
        return 1;
    }

    int code = (int)((unsigned long long)val & 0xFFU);
    state->should_exit = true;
    state->exit_code = code;
    return code;
}

static int builtin_jobs(size_t argc, char **argv) {
    if (argc > 1 && argv[1][0] == '-') {
        fprintf(stderr, "mysh: jobs: %s: unsupported option\n", argv[1]);
        return 2;
    }
    jobs_print_all();
    return 0;
}

static int builtin_fg(size_t argc, char **argv) {
    if (argc > 2) {
        fprintf(stderr, "mysh: fg: too many arguments\n");
        return 1;
    }
    return jobs_fg(argc == 2 ? argv[1] : nullptr);
}

static int builtin_bg(size_t argc, char **argv) {
    if (argc > 2) {
        fprintf(stderr, "mysh: bg: too many arguments\n");
        return 1;
    }
    return jobs_bg(argc == 2 ? argv[1] : nullptr);
}

static int builtin_kill(size_t argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr, "mysh: kill: usage: kill [-s sigspec | -sigspec] pid | %%job ...\n");
        return 2;
    }

    int sig = SIGTERM;
    size_t i = 1;

    if (strcmp(argv[i], "-s") == 0) {
        if (i + 1 >= argc) {
            fprintf(stderr, "mysh: kill: -s: option requires an argument\n");
            return 2;
        }
        if (!parse_signal_spec(argv[i + 1], &sig)) {
            fprintf(stderr, "mysh: kill: %s: invalid signal specification\n", argv[i + 1]);
            return 1;
        }
        i += 2;
    } else if (strcmp(argv[i], "--") == 0) {
        i++;
    } else if (argv[i][0] == '-' && argv[i][1] != '\0') {
        if (!parse_signal_spec(argv[i] + 1, &sig)) {
            fprintf(stderr, "mysh: kill: %s: invalid signal specification\n", argv[i] + 1);
            return 1;
        }
        i++;
    }

    if (i < argc && strcmp(argv[i], "--") == 0) {
        i++;
    }

    if (i >= argc) {
        fprintf(stderr, "mysh: kill: usage: kill [-s sigspec | -sigspec] pid | %%job ...\n");
        return 2;
    }

    int status = 0;
    for (; i < argc; ++i) {
        if (argv[i][0] == '%') {
            if (jobs_kill_spec(argv[i], sig) != 0) {
                status = 1;
            }
            continue;
        }

        long long pid_val = 0;
        if (!parse_long_long(argv[i], &pid_val)) {
            fprintf(stderr, "mysh: kill: %s: arguments must be process or job IDs\n", argv[i]);
            status = 1;
            continue;
        }
        if (kill((pid_t)pid_val, sig) < 0) {
            fprintf(stderr, "mysh: kill: (%lld): %s\n", pid_val, strerror(errno));
            status = 1;
        }
    }
    return status;
}

static int builtin_wait(size_t argc, char **argv) {
    if (argc == 1) {
        return jobs_wait_all();
    }
    int status = 0;
    for (size_t i = 1; i < argc; ++i) {
        status = jobs_wait_target(argv[i]);
    }
    return status;
}

bool builtin_is_builtin(const char *name) {
    if (name == nullptr) {
        return false;
    }
    return strcmp(name, "cd") == 0 ||
           strcmp(name, "pwd") == 0 ||
           strcmp(name, "echo") == 0 ||
           strcmp(name, "help") == 0 ||
           strcmp(name, "exit") == 0 ||
           strcmp(name, "jobs") == 0 ||
           strcmp(name, "fg") == 0 ||
           strcmp(name, "bg") == 0 ||
           strcmp(name, "kill") == 0 ||
           strcmp(name, "wait") == 0;
}

int builtin_run(size_t argc, char **argv, shell_state_t *state) {
    if (argc == 0 || argv == nullptr || argv[0] == nullptr) {
        return 0;
    }
    if (strcmp(argv[0], "exit") != 0) {
        state->exit_warned = false;
    }

    if (strcmp(argv[0], "cd") == 0) {
        return builtin_cd(argc, argv);
    }
    if (strcmp(argv[0], "pwd") == 0) {
        return builtin_pwd(argc, argv);
    }
    if (strcmp(argv[0], "echo") == 0) {
        return builtin_echo(argc, argv);
    }
    if (strcmp(argv[0], "help") == 0) {
        return builtin_help();
    }
    if (strcmp(argv[0], "exit") == 0) {
        return builtin_exit(argc, argv, state);
    }
    if (strcmp(argv[0], "jobs") == 0) {
        return builtin_jobs(argc, argv);
    }
    if (strcmp(argv[0], "fg") == 0) {
        return builtin_fg(argc, argv);
    }
    if (strcmp(argv[0], "bg") == 0) {
        return builtin_bg(argc, argv);
    }
    if (strcmp(argv[0], "kill") == 0) {
        return builtin_kill(argc, argv);
    }
    if (strcmp(argv[0], "wait") == 0) {
        return builtin_wait(argc, argv);
    }
    return 127;
}
