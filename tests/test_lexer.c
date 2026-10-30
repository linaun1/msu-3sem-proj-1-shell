#include "../src/lexer.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int tests_passed = 0;

static void assert_tokens(const char *input, const token_type_t *expected_types,
                          const char *const *expected_values, size_t expected_count) {
    token_list_t list = { 0 };
    lexer_error_t err = { 0 };
    lexer_status_t st = lexer_tokenize(input, &list, &err);
    if (st != LEX_OK) {
        fprintf(stderr, "FAIL: input [%s] failed with status %d: %s\n",
                input, st, err.message);
        exit(1);
    }

    if (list.count != expected_count + 1) {
        fprintf(stderr, "FAIL: input [%s]: expected %zu tokens (+EOF), got %zu\n",
                input, expected_count, list.count);
        exit(1);
    }

    for (size_t i = 0; i < expected_count; ++i) {
        if (list.tokens[i].type != expected_types[i]) {
            fprintf(stderr, "FAIL: input [%s] token %zu: expected type %s, got %s\n",
                    input, i, token_type_name(expected_types[i]),
                    token_type_name(list.tokens[i].type));
            exit(1);
        }
        if (expected_values[i] != nullptr && list.tokens[i].type == TOKEN_WORD) {
            if (list.tokens[i].value == nullptr ||
                strcmp(list.tokens[i].value, expected_values[i]) != 0) {
                fprintf(stderr, "FAIL: input [%s] token %zu: expected value [%s], got [%s]\n",
                        input, i, expected_values[i],
                        list.tokens[i].value ? list.tokens[i].value : "NULL");
                exit(1);
            }
        }
    }

    assert(list.tokens[expected_count].type == TOKEN_EOF);
    token_list_free(&list);
    tests_passed++;
}

static void assert_lex_error(const char *input, lexer_status_t expected_status) {
    token_list_t list = { 0 };
    lexer_error_t err = { 0 };
    lexer_status_t st = lexer_tokenize(input, &list, &err);
    if (st != expected_status) {
        fprintf(stderr, "FAIL: input [%s]: expected error %d, got %d (%s)\n",
                input, expected_status, st, err.message);
        token_list_free(&list);
        exit(1);
    }
    assert(list.tokens == nullptr && list.count == 0);
    assert(strlen(err.message) > 0);
    tests_passed++;
}

static void test_simple_words(void) {
    const token_type_t types[] = { TOKEN_WORD, TOKEN_WORD, TOKEN_WORD };
    const char *const vals[] = { "ls", "-la", "/tmp" };
    assert_tokens("  ls \t -la   /tmp  ", types, vals, 3);
}

static void test_all_operators_and_max_munch(void) {
    const token_type_t types[] = {
        TOKEN_LPAREN,
        TOKEN_WORD,
        TOKEN_AND_IF,
        TOKEN_WORD,
        TOKEN_RPAREN,
        TOKEN_OR_IF,
        TOKEN_WORD,
        TOKEN_PIPE,
        TOKEN_WORD,
        TOKEN_REDIR_IN,
        TOKEN_WORD,
        TOKEN_REDIR_OUT,
        TOKEN_WORD,
        TOKEN_REDIR_APPEND,
        TOKEN_WORD,
        TOKEN_SEMI,
        TOKEN_WORD,
        TOKEN_AMP
    };
    const char *const vals[] = {
        "(", "cmd1", "&&", "cmd2", ")", "||", "cmd3", "|", "cmd4",
        "<", "in", ">", "out", ">>", "app", ";", "bg", "&"
    };
    assert_tokens("(cmd1&&cmd2)||cmd3|cmd4<in>out>>app;bg&", types, vals, 18);
}

static void test_single_quotes(void) {
    const token_type_t types[] = { TOKEN_WORD, TOKEN_WORD, TOKEN_WORD };
    const char *const vals[] = {
        "echo",
        "hello | world && ; () < > >>",
        "a\\nb\\tc\\\"#notcomment"
    };
    assert_tokens("echo 'hello | world && ; () < > >>' 'a\\nb\\tc\\\"#notcomment'",
                  types, vals, 3);
}

static void test_double_quotes(void) {
    const token_type_t types[] = { TOKEN_WORD, TOKEN_WORD, TOKEN_WORD };
    const char *const vals[] = {
        "echo",
        "a\\tb\\nc",
        "quote:\" slash:\\ cont:end"
    };
    assert_tokens("echo \"a\\tb\\nc\" \"quote:\\\" slash:\\\\ cont:\\\nend\"",
                  types, vals, 3);
}

static void test_concatenation_and_empty_quotes(void) {
    const token_type_t types[] = {
        TOKEN_WORD, TOKEN_WORD, TOKEN_WORD, TOKEN_WORD, TOKEN_WORD
    };
    const char *const vals[] = {
        "ab cd",
        "",
        "",
        "",
        "prefix_mid_suffix"
    };
    assert_tokens("a\"b c\"d \"\" '' \"\"''\"\" 'prefix_'\"mid_\"suffix",
                  types, vals, 5);
}

static void test_backslash_escaping_and_continuation(void) {
    const token_type_t types[] = {
        TOKEN_WORD, TOKEN_WORD, TOKEN_AND_IF, TOKEN_WORD
    };
    const char *const vals[] = {
        "echo",
        "hello world|&;()<>\"'#",
        "&&",
        "done"
    };
    assert_tokens("ec\\\nho hello\\ world\\|\\&\\;\\(\\)\\<\\>\\\"\\'\\# &\\\n& \\\ndone",
                  types, vals, 4);
}

static void test_comments(void) {
    const token_type_t types[] = {
        TOKEN_WORD, TOKEN_WORD, TOKEN_WORD, TOKEN_WORD,
        TOKEN_SEMI, TOKEN_NEWLINE, TOKEN_WORD
    };
    const char *const vals[] = {
        "echo", "foo#bar", "#not_comment_1", "#not_comment_2",
        ";", "\n", "next"
    };
    assert_tokens("echo foo#bar \"\"#not_comment_1 \\#not_comment_2;# comment here\nnext # trailing",
                  types, vals, 7);
}

static void test_errors_and_unsupported(void) {
    assert_lex_error("echo 'unclosed", LEX_ERR_UNCLOSED_SINGLE_QUOTE);
    assert_lex_error("echo \"unclosed", LEX_ERR_UNCLOSED_DOUBLE_QUOTE);
    assert_lex_error("echo \"unclosed\\\"", LEX_ERR_UNCLOSED_DOUBLE_QUOTE);
    assert_lex_error("echo \\", LEX_ERR_TRAILING_BACKSLASH);

    assert_lex_error("cat << EOF", LEX_ERR_UNSUPPORTED);
    assert_lex_error("cat <<< word", LEX_ERR_UNSUPPORTED);
    assert_lex_error("cat <> file", LEX_ERR_UNSUPPORTED);
    assert_lex_error("echo hi >| file", LEX_ERR_UNSUPPORTED);
    assert_lex_error("echo hi &> file", LEX_ERR_UNSUPPORTED);
    assert_lex_error("echo hi >&2", LEX_ERR_UNSUPPORTED);
    assert_lex_error("cat <&0", LEX_ERR_UNSUPPORTED);
    assert_lex_error("cmd1 |& cmd2", LEX_ERR_UNSUPPORTED);
    assert_lex_error("cmd1 ;; cmd2", LEX_ERR_UNSUPPORTED);

    assert_lex_error("echo hi 2> err.txt", LEX_ERR_UNSUPPORTED);
    assert_lex_error("echo hi 10>> err.txt", LEX_ERR_UNSUPPORTED);
    assert_lex_error("cat 0< in.txt", LEX_ERR_UNSUPPORTED);
    assert_lex_error("echo hi {fd}> out.txt", LEX_ERR_UNSUPPORTED);

    const token_type_t ok_types[] = {
        TOKEN_WORD, TOKEN_WORD, TOKEN_REDIR_OUT, TOKEN_WORD
    };
    const char *const ok_vals[] = { "echo", "2", ">", "out.txt" };
    assert_tokens("echo 2 > out.txt", ok_types, ok_vals, 4);
    assert_tokens("echo \"2\"> out.txt", ok_types, ok_vals, 4);
}

static void test_line_continuation_detector(void) {
    assert(lexer_needs_line_continuation("echo \\\n", false) == true);
    assert(lexer_needs_line_continuation("echo \\\\\n", false) == false);
    assert(lexer_needs_line_continuation("echo \\\\\\\n", false) == true);
    assert(lexer_needs_line_continuation("echo '# \\\n", false) == false);
    assert(lexer_needs_line_continuation("echo # comment \\\n", false) == false);
    assert(lexer_needs_line_continuation("echo \"hello\n", false) == false);
    assert(lexer_needs_line_continuation("echo \"hello\n", true) == true);
    assert(lexer_needs_line_continuation("echo 'hello\n", true) == true);
    tests_passed += 8;
}

int main(void) {
    test_simple_words();
    test_all_operators_and_max_munch();
    test_single_quotes();
    test_double_quotes();
    test_concatenation_and_empty_quotes();
    test_backslash_escaping_and_continuation();
    test_comments();
    test_errors_and_unsupported();
    test_line_continuation_detector();

    printf("All %d lexer test assertions passed successfully!\n", tests_passed);
    return 0;
}
