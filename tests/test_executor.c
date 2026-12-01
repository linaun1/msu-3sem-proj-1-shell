#include "../src/executor.h"
#include "../src/jobs.h"
#include "../src/lexer.h"
#include "../src/parser.h"

#include <assert.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int tests_passed = 0;

static int run_cmd(const char *cmd, shell_state_t *state) {
    token_list_t tokens = { 0 };
    lexer_error_t lex_err = { 0 };
    assert(lexer_tokenize(cmd, &tokens, &lex_err) == LEX_OK);

    ast_node_t *ast = nullptr;
    parser_error_t parse_err = { 0 };
    assert(parser_parse(&tokens, &ast, &parse_err) == PARSE_OK);
    token_list_free(&tokens);

    int status = execute_ast(ast, state);
    ast_free(ast);
    return status;
}

static void read_file_str(const char *path, char *buf, size_t buf_size) {
    FILE *f = fopen(path, "r");
    assert(f != nullptr);
    size_t n = fread(buf, 1, buf_size - 1, f);
    buf[n] = '\0';
    fclose(f);
}

static void test_external_commands_and_exit_codes(const char *tmpdir) {
    shell_state_t state = { 0 };
    assert(run_cmd("true", &state) == 0);
    assert(state.last_status == 0);
    tests_passed++;

    assert(run_cmd("false", &state) == 1);
    assert(state.last_status == 1);
    tests_passed++;

    assert(run_cmd("definitely_nonexistent_cmd_xyz_12345", &state) == 127);
    assert(state.last_status == 127);
    tests_passed++;

    assert(run_cmd("/no/such/path/binary", &state) == 127);
    tests_passed++;

    char cmd[512];
    snprintf(cmd, sizeof(cmd), "%s", tmpdir);
    assert(run_cmd(cmd, &state) == 126);
    tests_passed++;

    char noexec_path[512];
    snprintf(noexec_path, sizeof(noexec_path), "%s/noexec_file", tmpdir);
    int fd = open(noexec_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    assert(fd >= 0);
    close(fd);
    assert(run_cmd(noexec_path, &state) == 126);
    unlink(noexec_path);
    tests_passed++;

    assert(run_cmd("sh -c 'kill -9 $$'", &state) == 128 + SIGKILL);
    tests_passed++;
}

static void test_redirections(const char *tmpdir) {
    shell_state_t state = { 0 };
    char f1[512];
    char f2[512];
    char cmd[1200];
    char buf[512];

    snprintf(f1, sizeof(f1), "%s/out1.txt", tmpdir);
    snprintf(f2, sizeof(f2), "%s/out2.txt", tmpdir);

    snprintf(cmd, sizeof(cmd), "/bin/echo hello world > %s", f1);
    assert(run_cmd(cmd, &state) == 0);
    read_file_str(f1, buf, sizeof(buf));
    assert(strcmp(buf, "hello world\n") == 0);
    tests_passed++;

    snprintf(cmd, sizeof(cmd), "/bin/echo second >> %s", f1);
    assert(run_cmd(cmd, &state) == 0);
    read_file_str(f1, buf, sizeof(buf));
    assert(strcmp(buf, "hello world\nsecond\n") == 0);
    tests_passed++;

    snprintf(cmd, sizeof(cmd), "cat < %s > %s", f1, f2);
    assert(run_cmd(cmd, &state) == 0);
    read_file_str(f2, buf, sizeof(buf));
    assert(strcmp(buf, "hello world\nsecond\n") == 0);
    tests_passed++;

    snprintf(cmd, sizeof(cmd), "> %s /bin/echo final > %s", f1, f2);
    assert(run_cmd(cmd, &state) == 0);
    read_file_str(f1, buf, sizeof(buf));
    assert(strcmp(buf, "") == 0);
    read_file_str(f2, buf, sizeof(buf));
    assert(strcmp(buf, "final\n") == 0);
    tests_passed++;

    snprintf(cmd, sizeof(cmd), "cat < %s/missing_input.txt", tmpdir);
    assert(run_cmd(cmd, &state) == 1);
    tests_passed++;

    unlink(f1);
    unlink(f2);
}

static void test_builtin_echo_and_help(const char *tmpdir) {
    shell_state_t state = { 0 };
    char out[512];
    char cmd[1024];
    char buf[2048];
    snprintf(out, sizeof(out), "%s/echo.txt", tmpdir);

    snprintf(cmd, sizeof(cmd), "echo a b c > %s", out);
    assert(run_cmd(cmd, &state) == 0);
    read_file_str(out, buf, sizeof(buf));
    assert(strcmp(buf, "a b c\n") == 0);
    tests_passed++;

    snprintf(cmd, sizeof(cmd), "echo -n -n hello world > %s", out);
    assert(run_cmd(cmd, &state) == 0);
    read_file_str(out, buf, sizeof(buf));
    assert(strcmp(buf, "hello world") == 0);
    tests_passed++;

    snprintf(cmd, sizeof(cmd), "echo -nx test > %s", out);
    assert(run_cmd(cmd, &state) == 0);
    read_file_str(out, buf, sizeof(buf));
    assert(strcmp(buf, "-nx test\n") == 0);
    tests_passed++;

    snprintf(cmd, sizeof(cmd), "echo > %s", out);
    assert(run_cmd(cmd, &state) == 0);
    read_file_str(out, buf, sizeof(buf));
    assert(strcmp(buf, "\n") == 0);
    tests_passed++;

    snprintf(cmd, sizeof(cmd), "help > %s", out);
    assert(run_cmd(cmd, &state) == 0);
    read_file_str(out, buf, sizeof(buf));
    assert(strstr(buf, "mysh") != nullptr);
    assert(strstr(buf, "jobs") != nullptr);
    tests_passed++;

    unlink(out);
}

static void test_builtin_cd_and_pwd(const char *tmpdir) {
    shell_state_t state = { 0 };
    char orig_cwd[1024];
    assert(getcwd(orig_cwd, sizeof(orig_cwd)) != nullptr);

    char out[512];
    char cmd[1024];
    char buf[1024];
    snprintf(out, sizeof(out), "%s/pwd.txt", tmpdir);

    snprintf(cmd, sizeof(cmd), "cd %s", tmpdir);
    assert(run_cmd(cmd, &state) == 0);
    tests_passed++;

    snprintf(cmd, sizeof(cmd), "pwd > %s", out);
    assert(run_cmd(cmd, &state) == 0);
    read_file_str(out, buf, sizeof(buf));
    char expected[1026];
    snprintf(expected, sizeof(expected), "%s\n", tmpdir);
    assert(strcmp(buf, expected) == 0);
    tests_passed++;

    assert(run_cmd("cd -", &state) == 1);
    assert(run_cmd("pwd -P", &state) == 2);
    assert(run_cmd("cd /nonexistent_dir_xyz_999", &state) == 1);
    assert(run_cmd("cd a b", &state) == 1);
    tests_passed += 4;

    assert(chdir(orig_cwd) == 0);
    unlink(out);
}

static void test_pipelines_lists_and_subshells(const char *tmpdir) {
    shell_state_t state = { 0 };
    char out[512];
    char cmd[1200];
    char buf[1024];
    char orig_cwd[1024];
    char now_cwd[1024];
    assert(getcwd(orig_cwd, sizeof(orig_cwd)) != nullptr);
    snprintf(out, sizeof(out), "%s/pipe.txt", tmpdir);

    snprintf(cmd, sizeof(cmd), "echo hello world | tr a-z A-Z | cat > %s", out);
    assert(run_cmd(cmd, &state) == 0);
    read_file_str(out, buf, sizeof(buf));
    assert(strcmp(buf, "HELLO WORLD\n") == 0);
    tests_passed++;

    assert(run_cmd("false | true", &state) == 0);
    assert(run_cmd("true | false", &state) == 1);
    tests_passed += 2;

    snprintf(cmd, sizeof(cmd), "cd %s | cat", tmpdir);
    assert(run_cmd(cmd, &state) == 0);
    assert(getcwd(now_cwd, sizeof(now_cwd)) != nullptr);
    assert(strcmp(now_cwd, orig_cwd) == 0);
    tests_passed++;

    snprintf(cmd, sizeof(cmd), "true && false || echo ok > %s", out);
    assert(run_cmd(cmd, &state) == 0);
    read_file_str(out, buf, sizeof(buf));
    assert(strcmp(buf, "ok\n") == 0);
    tests_passed++;

    snprintf(cmd, sizeof(cmd), "false || false && echo bad > %s || echo good > %s", out, out);
    assert(run_cmd(cmd, &state) == 0);
    read_file_str(out, buf, sizeof(buf));
    assert(strcmp(buf, "good\n") == 0);
    tests_passed++;

    snprintf(cmd, sizeof(cmd), "(cd %s; pwd) > %s", tmpdir, out);
    assert(run_cmd(cmd, &state) == 0);
    read_file_str(out, buf, sizeof(buf));
    char expected[1026];
    snprintf(expected, sizeof(expected), "%s\n", tmpdir);
    assert(strcmp(buf, expected) == 0);
    assert(getcwd(now_cwd, sizeof(now_cwd)) != nullptr);
    assert(strcmp(now_cwd, orig_cwd) == 0);
    tests_passed++;

    snprintf(cmd, sizeof(cmd), "((echo one; echo two)) | wc -l > %s", out);
    assert(run_cmd(cmd, &state) == 0);
    read_file_str(out, buf, sizeof(buf));
    assert(strstr(buf, "2") != nullptr);
    tests_passed++;

    assert(run_cmd("(exit 17)", &state) == 17);
    assert(state.should_exit == false);
    tests_passed++;

    unlink(out);
}

static void test_background_jobs_kill_and_wait(const char *tmpdir) {
    shell_state_t state = { 0 };
    char out[512];
    char cmd[1024];
    char buf[1024];
    snprintf(out, sizeof(out), "%s/jobs.txt", tmpdir);

    assert(run_cmd("fg", &state) == 1);
    assert(run_cmd("bg", &state) == 1);
    tests_passed += 2;

    snprintf(cmd, sizeof(cmd), "sleep 0.1 & jobs > %s; wait", out);
    assert(run_cmd(cmd, &state) == 0);
    read_file_str(out, buf, sizeof(buf));
    assert(strstr(buf, "[1]+") != nullptr);
    assert(strstr(buf, "Running") != nullptr);
    tests_passed++;

    assert(run_cmd("sh -c 'exit 9' & wait %1", &state) == 9);
    tests_passed++;

    assert(run_cmd("sleep 30 & kill -TERM %1; wait %1", &state) == 128 + SIGTERM);
    tests_passed++;

    assert(run_cmd("sleep 30 & kill -9 %1; wait %1", &state) == 128 + SIGKILL);
    tests_passed++;

    assert(run_cmd("wait %99", &state) == 127);
    tests_passed++;

    unlink(out);
}

static void test_builtin_exit(void) {
    shell_state_t state = { .last_status = 7 };
    assert(run_cmd("exit", &state) == 7);
    assert(state.should_exit == true && state.exit_code == 7);
    tests_passed++;

    state = (shell_state_t){ 0 };
    assert(run_cmd("exit 42", &state) == 42);
    assert(state.should_exit == true && state.exit_code == 42);
    tests_passed++;

    state = (shell_state_t){ 0 };
    assert(run_cmd("exit 256", &state) == 0);
    assert(state.should_exit == true && state.exit_code == 0);
    tests_passed++;

    state = (shell_state_t){ 0 };
    assert(run_cmd("exit -1", &state) == 255);
    assert(state.should_exit == true && state.exit_code == 255);
    tests_passed++;

    state = (shell_state_t){ 0 };
    assert(run_cmd("exit notanumber", &state) == 2);
    assert(state.should_exit == true && state.exit_code == 2);
    tests_passed++;

    state = (shell_state_t){ 0 };
    assert(run_cmd("exit 1 2", &state) == 1);
    assert(state.should_exit == false);
    tests_passed++;
}

int main(void) {
    jobs_init(false);

    char tmpl[] = "/tmp/mysh_exec_XXXXXX";
    char *tmpdir = mkdtemp(tmpl);
    assert(tmpdir != nullptr);

    test_external_commands_and_exit_codes(tmpdir);
    test_redirections(tmpdir);
    test_builtin_echo_and_help(tmpdir);
    test_builtin_cd_and_pwd(tmpdir);
    test_pipelines_lists_and_subshells(tmpdir);
    test_background_jobs_kill_and_wait(tmpdir);
    test_builtin_exit();

    jobs_cleanup();
    rmdir(tmpdir);
    printf("All %d executor test assertions passed successfully!\n", tests_passed);
    return 0;
}
