ifeq ($(origin CC), default)
CC = gcc
endif
CSTD := $(shell $(CC) -std=c23 -x c -E /dev/null >/dev/null 2>&1 && echo -std=c23 || echo -std=c2x)
CFLAGS_BASE = $(CSTD) -Wall -Wextra -D_POSIX_C_SOURCE=200809L -Isrc
CFLAGS_RELEASE = $(CFLAGS_BASE) -O2
CFLAGS_DEBUG = $(CFLAGS_BASE) -g -O0 -fsanitize=address,undefined
LDFLAGS_DEBUG = -fsanitize=address,undefined

TARGET = mysh
TEST_LEXER = test_lexer
TEST_PARSER = test_parser
TEST_EXECUTOR = test_executor

LIB_SRCS = src/lexer.c src/parser.c src/redir.c src/builtins.c src/jobs.c src/executor.c
SRCS = src/main.c $(LIB_SRCS)
HEADERS = src/lexer.h src/parser.h src/redir.h src/builtins.h src/jobs.h src/executor.h

.PHONY: all debug clean test integration

all: $(TARGET)

$(TARGET): $(SRCS) $(HEADERS)
	$(CC) $(CFLAGS_RELEASE) $(SRCS) -o $(TARGET)

debug: $(SRCS) $(HEADERS)
	$(CC) $(CFLAGS_DEBUG) $(SRCS) -o $(TARGET) $(LDFLAGS_DEBUG)

test: tests/test_lexer.c tests/test_parser.c tests/test_executor.c $(LIB_SRCS) $(HEADERS)
	$(CC) $(CFLAGS_DEBUG) tests/test_lexer.c $(LIB_SRCS) -o $(TEST_LEXER) $(LDFLAGS_DEBUG)
	./$(TEST_LEXER)
	$(CC) $(CFLAGS_DEBUG) tests/test_parser.c $(LIB_SRCS) -o $(TEST_PARSER) $(LDFLAGS_DEBUG)
	./$(TEST_PARSER)
	$(CC) $(CFLAGS_DEBUG) tests/test_executor.c $(LIB_SRCS) -o $(TEST_EXECUTOR) $(LDFLAGS_DEBUG)
	./$(TEST_EXECUTOR)

integration: $(TARGET)
	python3 tests/test_integration.py

clean:
	rm -f $(TARGET) $(TEST_LEXER) $(TEST_PARSER) $(TEST_EXECUTOR) *.o src/*.o tests/*.o
