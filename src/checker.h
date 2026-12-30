#ifndef ARSENAL_CHECKER_H
#define ARSENAL_CHECKER_H

#include "ast.h"

typedef struct CheckError {
    bool has_error;
    int line;
    int col;
    const char *file;   /* the file of a folder build the error is in, else NULL */
    char msg[256];
} CheckError;

/* True if a value of this type holds something that must be freed or closed. */
bool type_owns(const Program *prog, const TypeRef *type);

/* True if a value of this type is a string or a struct with one inside. */
bool holds_strings(const Program *prog, const TypeRef *type);

bool check_program(Program *prog, CheckError *err);

#endif /* ARSENAL_CHECKER_H */
