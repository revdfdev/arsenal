#ifndef ARSENAL_CHECKER_H
#define ARSENAL_CHECKER_H

#include "ast.h"

typedef struct CheckError {
    bool has_error;
    int line;
    int col;
    char msg[256];
} CheckError;

bool check_program(Program *prog, CheckError *err);

#endif /* ARSENAL_CHECKER_H */
