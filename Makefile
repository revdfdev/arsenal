CC ?= cc
CFLAGS := -std=c11 -Wall -Wextra -Werror -Wpedantic -O2 -g -fstack-protector-strong -D_FORTIFY_SOURCE=2 -fPIE
LDFLAGS := -pthread -pie -Wl,-z,relro,-z,now -Wl,-z,noexecstack

SRCS := \
	src/main.c \
	src/lexer.c \
	src/parser.c \
	src/checker.c \
	src/codegen.c

HEADERS := \
	src/ast.h \
	src/lexer.h \
	src/parser.h \
	src/checker.h \
	src/codegen.h

BIN := beru

.PHONY: all clean test sanitize fuzz random bench guide

all: $(BIN)

$(BIN): $(SRCS) $(HEADERS)
	$(CC) $(CFLAGS) $(SRCS) -o $(BIN) $(LDFLAGS)

test: $(BIN)
	./tests/run_tests.sh

sanitize: $(BIN)
	./tests/sanitize.sh

fuzz: $(BIN)
	python3 tests/fuzz.py

random: $(BIN)
	python3 tests/random_programs.py

bench: $(BIN)
	python3 bench/run.py

guide: $(BIN)
	python3 tests/guide_examples.py

clean:
	rm -f $(BIN)
	rm -rf tests/.tmp
