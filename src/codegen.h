#ifndef BERU_CODEGEN_H
#define BERU_CODEGEN_H

#include "ast.h"

#include <stdio.h>

bool emit_c11(const Program *prog, FILE *out);

#endif /* BERU_CODEGEN_H */
