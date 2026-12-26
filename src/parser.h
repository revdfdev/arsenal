#ifndef ARSENAL_PARSER_H
#define ARSENAL_PARSER_H

#include "ast.h"
#include "lexer.h"

typedef struct ParseError {
    bool has_error;
    int line;
    int col;
    char msg[256];
} ParseError;

Program *parse_program(const char *src, size_t len, ParseError *err);
void free_program(Program *prog);

#endif /* ARSENAL_PARSER_H */
