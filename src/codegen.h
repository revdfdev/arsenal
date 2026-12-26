#ifndef ARSENAL_CODEGEN_H
#define ARSENAL_CODEGEN_H

#include "ast.h"

#include <stdio.h>

bool emit_c11(const Program *prog, FILE *out);

#endif /* ARSENAL_CODEGEN_H */
