#include "../src/lexer.h"
#include "../src/parser.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int tests_passed = 0;

static ast_node_t *must_parse(const char *input) {
    token_list_t tokens = { 0 };
    lexer_error_t lex_err = { 0 };
    assert(lexer_tokenize(input, &tokens, &lex_err) == LEX_OK);

    ast_node_t *root = nullptr;
    parser_error_t parse_err = { 0 };
    parser_status_t st = parser_parse(&tokens, &root, &parse_err);
    token_list_free(&tokens);

    if (st != PARSE_OK) {
        fprintf(stderr, "FAIL: expected valid parse for [%s], got error: %s\n",
                input, parse_err.message);
        exit(1);
    }
    tests_passed++;
    return root;
}

static void assert_parse_error(const char *input, parser_status_t expected_st) {
    token_list_t tokens = { 0 };
    lexer_error_t lex_err = { 0 };
    assert(lexer_tokenize(input, &tokens, &lex_err) == LEX_OK);

    ast_node_t *root = nullptr;
    parser_error_t parse_err = { 0 };
    parser_status_t st = parser_parse(&tokens, &root, &parse_err);
    token_list_free(&tokens);

    if (st != expected_st) {
        fprintf(stderr, "FAIL: input [%s]: expected status %d, got %d\n",
                input, expected_st, st);
        ast_free(root);
        exit(1);
    }
    assert(root == nullptr);
    assert(strlen(parse_err.message) > 0);
    tests_passed++;
}

static void test_simple_and_redirections(void) {
    ast_node_t *n = must_parse("> out.txt echo hello < in.txt world >> app.log");
    assert(n != nullptr && n->type == NODE_SIMPLE);
    assert(n->data.simple.argc == 3);
    assert(strcmp(n->data.simple.argv[0], "echo") == 0);
    assert(strcmp(n->data.simple.argv[1], "hello") == 0);
    assert(strcmp(n->data.simple.argv[2], "world") == 0);
    assert(n->data.simple.argv[3] == nullptr);

    assert(n->data.simple.redirs.count == 3);
    assert(n->data.simple.redirs.items[0].type == REDIR_OUT);
    assert(strcmp(n->data.simple.redirs.items[0].target, "out.txt") == 0);
    assert(n->data.simple.redirs.items[1].type == REDIR_IN);
    assert(strcmp(n->data.simple.redirs.items[1].target, "in.txt") == 0);
    assert(n->data.simple.redirs.items[2].type == REDIR_APPEND);
    assert(strcmp(n->data.simple.redirs.items[2].target, "app.log") == 0);
    ast_free(n);
}

static void test_pipeline(void) {
    ast_node_t *n = must_parse("cat file.txt | grep foo | wc -l");
    assert(n != nullptr && n->type == NODE_PIPELINE);
    assert(n->data.pipeline.count == 3);
    assert(n->data.pipeline.commands[0]->type == NODE_SIMPLE);
    assert(strcmp(n->data.pipeline.commands[0]->data.simple.argv[0], "cat") == 0);
    assert(strcmp(n->data.pipeline.commands[1]->data.simple.argv[0], "grep") == 0);
    assert(strcmp(n->data.pipeline.commands[2]->data.simple.argv[0], "wc") == 0);
    ast_free(n);
}

static void test_and_or_precedence_and_associativity(void) {
    ast_node_t *n = must_parse("cmd1 && cmd2 | cmd3 || cmd4");
    assert(n != nullptr && n->type == NODE_AND_OR);
    assert(n->data.and_or.op == AND_OR_OR);
    assert(n->data.and_or.right->type == NODE_SIMPLE);
    assert(strcmp(n->data.and_or.right->data.simple.argv[0], "cmd4") == 0);

    ast_node_t *left = n->data.and_or.left;
    assert(left != nullptr && left->type == NODE_AND_OR);
    assert(left->data.and_or.op == AND_OR_AND);
    assert(left->data.and_or.left->type == NODE_SIMPLE);
    assert(left->data.and_or.right->type == NODE_PIPELINE);
    ast_free(n);
}

static void test_list_and_background(void) {
    ast_node_t *n = must_parse("sleep 5 & echo done ; ls\npwd");
    assert(n != nullptr && n->type == NODE_LIST);
    assert(n->data.list.count == 4);
    assert(n->data.list.items[0].background == true);
    assert(n->data.list.items[1].background == false);
    assert(n->data.list.items[2].background == false);
    assert(n->data.list.items[3].background == false);
    ast_free(n);

    ast_node_t *bg_single = must_parse("sleep 10 &");
    assert(bg_single != nullptr && bg_single->type == NODE_LIST);
    assert(bg_single->data.list.count == 1);
    assert(bg_single->data.list.items[0].background == true);
    ast_free(bg_single);
}

static void test_subshells(void) {
    ast_node_t *n = must_parse("((cd /tmp && ls) > out.txt) | wc -l");
    assert(n != nullptr && n->type == NODE_PIPELINE);
    assert(n->data.pipeline.count == 2);

    ast_node_t *outer_sub = n->data.pipeline.commands[0];
    assert(outer_sub->type == NODE_SUBSHELL);

    ast_node_t *inner_sub = outer_sub->data.subshell.body;
    assert(inner_sub->type == NODE_SUBSHELL);
    assert(inner_sub->data.subshell.redirs.count == 1);
    assert(strcmp(inner_sub->data.subshell.redirs.items[0].target, "out.txt") == 0);
    assert(inner_sub->data.subshell.body->type == NODE_AND_OR);
    ast_free(n);
}

static void test_empty_input(void) {
    ast_node_t *n = must_parse("   # only comment\n\n  ");
    assert(n == nullptr);
}

static void test_syntax_errors(void) {
    assert_parse_error("| wc", PARSE_ERR_SYNTAX);
    assert_parse_error("ls |", PARSE_ERR_SYNTAX);
    assert_parse_error("ls | | wc", PARSE_ERR_SYNTAX);
    assert_parse_error("&& ls", PARSE_ERR_SYNTAX);
    assert_parse_error("ls &&", PARSE_ERR_SYNTAX);
    assert_parse_error("ls ||", PARSE_ERR_SYNTAX);
    assert_parse_error("; ls", PARSE_ERR_SYNTAX);
    assert_parse_error("& ls", PARSE_ERR_SYNTAX);
    assert_parse_error("ls ; ; wc", PARSE_ERR_SYNTAX);
    assert_parse_error("ls & ; wc", PARSE_ERR_SYNTAX);
    assert_parse_error("()", PARSE_ERR_SYNTAX);
    assert_parse_error("(ls", PARSE_ERR_SYNTAX);
    assert_parse_error("ls)", PARSE_ERR_SYNTAX);
    assert_parse_error("(ls) extra_word", PARSE_ERR_SYNTAX);
    assert_parse_error("> out.txt", PARSE_ERR_SYNTAX);
    assert_parse_error("echo >", PARSE_ERR_SYNTAX);
    assert_parse_error("echo > | wc", PARSE_ERR_SYNTAX);
    assert_parse_error("echo hi > /dev/tcp/127.0.0.1/80", PARSE_ERR_UNSUPPORTED);
}

int main(void) {
    test_simple_and_redirections();
    test_pipeline();
    test_and_or_precedence_and_associativity();
    test_list_and_background();
    test_subshells();
    test_empty_input();
    test_syntax_errors();

    printf("All %d parser test assertions passed successfully!\n", tests_passed);
    return 0;
}
