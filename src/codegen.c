#define _POSIX_C_SOURCE 200809L /* open_memstream */

#include "codegen.h"
#include "checker.h"

#include <stdlib.h>
#include <string.h>

typedef struct ScopeItem {
    const char *name;
    size_t len;
    const TypeRef *type;
    bool is_gen_slot;
    int gen_pool_id;
    int depth;
    int hidden_count;       /* visible variables with this name when it was declared */
    bool needs_cleanup;
} ScopeItem;

typedef struct DeferItem {
    const Expr *call;
    int depth;
    size_t local_count;     /* variables declared before the 'defer' */
} DeferItem;

typedef struct GenPoolType {
    TypeRef *type;
    char key[128];
    int id;
} GenPoolType;

typedef struct ResType {
    TypeRef type;
    char key[128];
} ResType;

/* An expression already evaluated into the C variable _ars_t<id>. */
typedef struct Hoist {
    const Expr *expression;
    int id;
} Hoist;

typedef struct Codegen {
    const Program *prog;
    const FnDecl *cur_fn;
    FILE *out;
    int indent;
    int depth;
    int tmp_id;

    ScopeItem *locals;
    size_t local_count;
    size_t local_cap;

    DeferItem *defers;
    size_t defer_count;
    size_t defer_cap;

    GenPoolType *gen_pools;
    size_t gen_pool_count;
    size_t gen_pool_cap;

    ResType *res_types;
    size_t res_type_count;
    size_t res_type_cap;

    Hoist *hoists;
    size_t hoist_count;
    size_t hoist_cap;

    /* Pipes that are used once and freed after: emitted as (_ars_tN = pipe). */
    Hoist *used_pipes;
    size_t used_pipe_count;
    size_t used_pipe_cap;

    const Expr *handled; /* the call before an 'else err': its type no longer says it can fail */

    bool uses_container_helpers;    /* a list or pipe holds lists, maps, or handles */
    bool wrote_container_helpers;
    bool uses_temps;    /* the current function makes strings */
    int handler_depth;  /* inside this many 'else err' blocks */

    FILE *declarations; /* declarations of the current function's _ars_t variables */

    int *loop_depths;
    int *loop_handlers; /* handler_depth where each loop starts */
    size_t loop_count;
    size_t loop_cap;
} Codegen;

static void *xrealloc(void *p, size_t sz) {
    void *n = realloc(p, sz);
    if (!n) {
        fprintf(stderr, "arsenal: out of memory\n");
        exit(1);
    }
    return n;
}

static bool str_eq(const char *a, size_t alen, const char *b, size_t blen) {
    return alen == blen && memcmp(a, b, alen) == 0;
}

/* Field names go into the C code as they are, unless they could be a C keyword
 * or a macro there: every macro of the headers has a capital or a leading '_',
 * except errno. The new name must not meet a field that is really called that. */
static const char *field_prefix(const char *name, size_t len) {
    static const char *const taken[] = {
        "auto", "case", "char", "const", "default", "do", "double", "enum", "errno", "extern",
        "float", "goto", "inline", "long", "register", "restrict", "short", "signed", "sizeof",
        "static", "switch", "typedef", "union", "unsigned", "volatile", "asm", "typeof"
    };
    if (name[0] == '_' || (len > 4 && memcmp(name, "ars_", 4) == 0)) return "ars_f_";
    for (size_t i = 0; i < len; i++) {
        if (name[i] >= 'A' && name[i] <= 'Z') return "ars_f_";
    }
    for (size_t i = 0; i < sizeof(taken) / sizeof(taken[0]); i++) {
        if (str_eq(name, len, taken[i], strlen(taken[i]))) return "ars_f_";
    }
    return "";
}

static void emit_field_name(FILE *out, const char *name, size_t len) {
    fprintf(out, "%s%.*s", field_prefix(name, len), (int)len, name);
}

static void emit_indent(Codegen *g) {
    for (int i = 0; i < g->indent; i++) {
        fputs("    ", g->out);
    }
}

static void emit_type_base(FILE *out, const TypeRef *t) {
    switch (t->kind) {
        case TY_VOID:   fputs("void", out); break;
        case TY_INT:    fputs("ars_int", out); break;
        case TY_BOOL:   fputs("bool", out); break;
        case TY_STR:    fputs("ars_str", out); break;
        case TY_ARENA:  fputs("ArsArena", out); break;
        case TY_FILE:   fputs("ArsFile", out); break;
        case TY_SOCK:   fputs("ArsSock", out); break;
        case TY_MAP:    fputs("ArsMap", out); break;
        case TY_PIPE:   fputs("ArsPipe *", out); break;
        case TY_LIST:   fputs("ArsList", out); break;
        case TY_STRUCT: fprintf(out, "ars_s_%.*s", (int)t->name_len, t->name); break;
        default:        fputs("void", out); break;
    }
}

/* The C type of a plain pointer to a value of this type. A pipe is a pointer
 * already, so 'read' makes that pointer const and not the pipe. */
static void emit_pointer_type(FILE *out, const TypeRef *t, bool read_only) {
    if (read_only && t->kind != TY_PIPE) fputs("const ", out);
    emit_type_base(out, t);
    fputs(read_only && t->kind == TY_PIPE ? "const *" : " *", out);
}

static void emit_type_key(char *buf, size_t cap, const TypeRef *t) {
    if (t->borrow != BORROW_NONE && t->is_gen) {
        snprintf(buf, cap, "gen_ref");
        return;
    }
    switch (t->kind) {
        case TY_INT:    snprintf(buf, cap, "int"); break;
        case TY_BOOL:   snprintf(buf, cap, "bool"); break;
        case TY_STR:    snprintf(buf, cap, "str"); break;
        case TY_STRUCT: snprintf(buf, cap, "s_%.*s", (int)t->name_len, t->name); break;
        case TY_PIPE:   snprintf(buf, cap, "pipe"); break;
        case TY_LIST: {
            char inner[64];
            emit_type_key(inner, sizeof(inner), t->elem);
            snprintf(buf, cap, "list_%s", inner);
            break;
        }
        case TY_MAP: {
            char kbuf[32], vbuf[64];
            emit_type_key(kbuf, sizeof(kbuf), t->key);
            emit_type_key(vbuf, sizeof(vbuf), t->elem);
            snprintf(buf, cap, "map_%s_%s", kbuf, vbuf);
            break;
        }
        case TY_ARENA:  snprintf(buf, cap, "arena"); break;
        case TY_FILE:   snprintf(buf, cap, "file"); break;
        case TY_SOCK:   snprintf(buf, cap, "sock"); break;
        default:        snprintf(buf, cap, "unknown"); break;
    }
}

static void emit_type(FILE *out, const TypeRef *t) {
    if (t->can_fail) {
        char key[128];
        emit_type_key(key, sizeof(key), t);
        fprintf(out, "ars_res_%s", key);
        return;
    }
    if (t->borrow != BORROW_NONE && t->is_gen) {
        fputs("ArsGenRef", out);
    } else if (t->borrow != BORROW_NONE) {
        emit_pointer_type(out, t, t->borrow == BORROW_VIEW);
    } else {
        emit_type_base(out, t);
    }
}

static void emit_type_ok(FILE *out, const TypeRef *t) {
    TypeRef copy = *t;
    copy.can_fail = false;
    emit_type(out, &copy);
}

static void ensure_res_type(Codegen *g, const TypeRef *t) {
    char key[128];
    emit_type_key(key, sizeof(key), t);
    for (size_t i = 0; i < g->res_type_count; i++) {
        if (strcmp(g->res_types[i].key, key) == 0) return;
    }
    if (g->res_type_count == g->res_type_cap) {
        g->res_type_cap = g->res_type_cap ? g->res_type_cap * 2 : 8;
        g->res_types = xrealloc(g->res_types, g->res_type_cap * sizeof(ResType));
    }
    g->res_types[g->res_type_count].type = *t;
    snprintf(g->res_types[g->res_type_count].key,
             sizeof(g->res_types[g->res_type_count].key), "%s", key);
    g->res_type_count++;
}

static const FnDecl *find_fn(const Program *prog, const char *name, size_t len) {
    for (size_t i = 0; i < prog->fn_count; i++) {
        if (str_eq(prog->fns[i]->name, prog->fns[i]->name_len, name, len)) {
            return prog->fns[i];
        }
    }
    return NULL;
}

static int ensure_gen_pool(Codegen *g, TypeRef *t) {
    char key[128];
    emit_type_key(key, sizeof(key), t);
    for (size_t i = 0; i < g->gen_pool_count; i++) {
        if (strcmp(g->gen_pools[i].key, key) == 0) {
            return g->gen_pools[i].id;
        }
    }
    if (g->gen_pool_count == g->gen_pool_cap) {
        g->gen_pool_cap = g->gen_pool_cap ? g->gen_pool_cap * 2 : 8;
        g->gen_pools = xrealloc(g->gen_pools, g->gen_pool_cap * sizeof(GenPoolType));
    }
    int id = (int)g->gen_pool_count + 1;
    g->gen_pools[g->gen_pool_count].type = t;
    snprintf(g->gen_pools[g->gen_pool_count].key,
             sizeof(g->gen_pools[g->gen_pool_count].key), "%s", key);
    g->gen_pools[g->gen_pool_count].id = id;
    g->gen_pool_count++;
    return id;
}

/* The type of the error in 'else err'. */
static TypeRef message_type = { .kind = TY_STR };

static void collect_gen_pools_stmt(Codegen *g, Stmt *s);

static void collect_gen_pools_block(Codegen *g, Block *b) {
    if (!b) return;
    for (size_t i = 0; i < b->count; i++) {
        collect_gen_pools_stmt(g, b->stmts[i]);
    }
}

static void collect_gen_pools_stmt(Codegen *g, Stmt *s) {
    if (!s) return;
    switch (s->kind) {
        case STMT_LET:
        case STMT_VAR:
            if (s->as.var_decl.err_is_gen_slot) ensure_gen_pool(g, &message_type);
            collect_gen_pools_block(g, s->as.var_decl.err_block);
            if (s->as.var_decl.is_gen_slot) {
                TypeRef *ty = s->as.var_decl.type ? s->as.var_decl.type
                                                  : s->as.var_decl.init->resolved_type;
                s->as.var_decl.gen_pool_id = ensure_gen_pool(g, ty);
            }
            break;
        case STMT_IF:
            collect_gen_pools_block(g, s->as.if_stmt.then_block);
            collect_gen_pools_block(g, s->as.if_stmt.else_block);
            break;
        case STMT_WHILE:
            collect_gen_pools_block(g, s->as.while_stmt.body);
            break;
        case STMT_BLOCK:
            collect_gen_pools_block(g, s->as.block_stmt.block);
            break;
        default:
            break;
    }
}

static const ScopeItem *find_local(const Codegen *g, const char *name, size_t len) {
    for (size_t i = g->local_count; i > 0; i--) {
        if (str_eq(g->locals[i - 1].name, g->locals[i - 1].len, name, len)) return &g->locals[i - 1];
    }
    fprintf(stderr, "arsenal: internal error: no variable '%.*s'\n", (int)len, name);
    exit(1);
}

static ScopeItem new_local(const Codegen *g, const char *name, size_t len, const TypeRef *type) {
    ScopeItem local = {
        .name = name, .len = len, .type = type, .depth = g->depth, .needs_cleanup = true
    };
    for (size_t i = 0; i < g->local_count; i++) {
        if (str_eq(g->locals[i].name, g->locals[i].len, name, len)) local.hidden_count++;
    }
    return local;
}

static void push_local(Codegen *g, ScopeItem local) {
    if (g->local_count == g->local_cap) {
        g->local_cap = g->local_cap ? g->local_cap * 2 : 16;
        g->locals = xrealloc(g->locals, g->local_cap * sizeof(ScopeItem));
    }
    g->locals[g->local_count++] = local;
}

/* A variable that hides others gets its own C name, because cleanup and
 * deferred calls may still need the hidden ones. */
static void emit_local(FILE *out, const ScopeItem *local) {
    fputs("ars_v", out);
    if (local->hidden_count > 0) fprintf(out, "%d", local->hidden_count + 1);
    fprintf(out, "_%.*s", (int)local->len, local->name);
}

static void emit_variable(const Codegen *g, const Expr *identifier) {
    emit_local(g->out, find_local(g, identifier->as.ident.name, identifier->as.ident.len));
}

/* Moves a parameter or error message to a slot that saved references can refer
 * to. From here on its name means the slot. A shared string or pipe gets one
 * more user, because the slot releases it. */
static void move_to_slot(Codegen *g, const ScopeItem *source, TypeRef *type, bool is_shared) {
    ScopeItem slot = new_local(g, source->name, source->len, type);
    slot.is_gen_slot = true;
    slot.gen_pool_id = ensure_gen_pool(g, type);
    emit_indent(g);
    fputs("ArsGenRef ", g->out);
    emit_local(g->out, &slot);
    fprintf(g->out, " = ars_gen_alloc(&_ars_gp_%d);\n", slot.gen_pool_id);
    emit_indent(g);
    fputs("*((", g->out);
    emit_type_base(g->out, type);
    fputs(" *)ars_gen_deref(", g->out);
    emit_local(g->out, &slot);
    fprintf(g->out, ")) = %s(",
            !is_shared ? "" : type->kind == TY_PIPE ? "ars_pipe_retain" : "ars_str_retain");
    emit_local(g->out, source);
    fputs(");\n", g->out);
    push_local(g, slot);
}

static void push_defer(Codegen *g, const Expr *call) {
    if (g->defer_count == g->defer_cap) {
        g->defer_cap = g->defer_cap ? g->defer_cap * 2 : 8;
        g->defers = xrealloc(g->defers, g->defer_cap * sizeof(DeferItem));
    }
    g->defers[g->defer_count].call = call;
    g->defers[g->defer_count].depth = g->depth;
    g->defers[g->defer_count].local_count = g->local_count;
    g->defer_count++;
}

static void emit_expr(Codegen *g, const Expr *e);
static void emit_expression(Codegen *g, const Expr *e);

static bool holds_strings(const Program *prog, const TypeRef *type) {
    if (!type || type->borrow != BORROW_NONE) return false;
    if (type->kind != TY_STRUCT) return type->kind == TY_STR;
    for (size_t i = 0; i < prog->struct_count; i++) {
        StructDecl *struct_decl = prog->structs[i];
        if (!str_eq(struct_decl->name, struct_decl->name_len, type->name, type->name_len)) continue;
        if (!struct_decl->strings_known) {
            for (size_t field_index = 0; field_index < struct_decl->field_count; field_index++) {
                if (holds_strings(prog, struct_decl->fields[field_index].type)) struct_decl->has_strings = true;
            }
            struct_decl->strings_known = true;
        }
        return struct_decl->has_strings;
    }
    return false;
}

/* Does a value of this type have to be cleaned up? */
static bool needs_drop(const Program *prog, const TypeRef *type) {
    return type_owns(prog, type) || holds_strings(prog, type);
}

/* Can evaluating this leave strings that belong to the current statement? */
static bool makes_temps(const Expr *expression) {
    if (!expression || expression->kind == EXPR_STR) return false;
    const TypeRef *type = expression->resolved_type;
    if (type && (type->can_fail || (type->kind == TY_STR && type->borrow == BORROW_NONE))) return true;
    switch (expression->kind) {
        case EXPR_UNARY:  return makes_temps(expression->as.unary.operand);
        case EXPR_BINARY: return makes_temps(expression->as.binary.left) || makes_temps(expression->as.binary.right);
        case EXPR_FIELD:  return makes_temps(expression->as.field.object);
        case EXPR_INDEX:  return makes_temps(expression->as.index.object) || makes_temps(expression->as.index.index);
        case EXPR_CALL:
            if (expression->as.call.is_method && makes_temps(expression->as.call.receiver)) return true;
            for (size_t i = 0; i < expression->as.call.arg_count; i++) {
                if (makes_temps(expression->as.call.args[i])) return true;
            }
            return false;
        case EXPR_STRUCT_LIT:
            for (size_t i = 0; i < expression->as.struct_lit.init_count; i++) {
                if (makes_temps(expression->as.struct_lit.inits[i].value)) return true;
            }
            return false;
        case EXPR_PIPE_NEW: return makes_temps(expression->as.pipe_new.capacity);
        case EXPR_LIST_NEW: return makes_temps(expression->as.list_new.capacity);
        default: return false;
    }
}

/* Lets go of the strings made since the mark at this handler depth that nobody
 * stored. Depth 0 is the start of the function. */
static void emit_release_temps(Codegen *g, int handler_depth) {
    g->uses_temps = true;
    emit_indent(g);
    fprintf(g->out, "ars_temps_release(_ars_temps_%d);\n", handler_depth);
}

/* Emits an 'if' or loop condition, letting go of its strings before the body. */
static void emit_condition(Codegen *g, const Expr *condition) {
    if (!makes_temps(condition)) {
        emit_expr(g, condition);
        return;
    }
    g->uses_temps = true;
    fprintf(g->out, "ars_temps_condition(_ars_temps_%d, ", g->handler_depth);
    emit_expr(g, condition);
    fputc(')', g->out);
}

/* Runtime function that frees or closes a value of this type, given its
 * address. NULL if the type owns nothing or is a struct. */
static const char *drop_function(const TypeRef *type) {
    if (type->borrow != BORROW_NONE) return NULL;
    switch (type->kind) {
        case TY_LIST:  return "ars_list_free";
        case TY_MAP:   return "ars_map_free";
        case TY_FILE:  return "ars_file_close";
        case TY_SOCK:  return "ars_sock_close";
        case TY_ARENA: return "ars_arena_free";
        case TY_PIPE:  return "ars_drop_pipe";
        case TY_STR:   return "ars_drop_str";
        default:       return NULL;
    }
}

/* Runtime function that moves a value of this type out of a variable. */
static const char *move_function(const TypeRef *type) {
    switch (type->kind) {
        case TY_LIST:  return "ars_list_move";
        case TY_MAP:   return "ars_map_move";
        case TY_FILE:  return "ars_file_move";
        case TY_SOCK:  return "ars_sock_move";
        case TY_ARENA: return "ars_arena_move";
        default:       return NULL;
    }
}

static bool has_drop_function(const TypeRef *type) {
    return drop_function(type) || (type->kind == TY_STRUCT && type->borrow == BORROW_NONE);
}

/* Emits "name(" for the call that cleans up a value of this type. */
static void emit_drop_name(FILE *out, const TypeRef *type) {
    if (type->kind == TY_STRUCT) {
        fprintf(out, "ars_drop_s_%.*s(", (int)type->name_len, type->name);
    } else {
        fprintf(out, "%s(", drop_function(type));
    }
}

/* The same as a new statement. */
static bool emit_drop_open(Codegen *g, const TypeRef *type) {
    if (!has_drop_function(type)) return false;
    emit_indent(g);
    emit_drop_name(g->out, type);
    return true;
}

/* 'moved' was just moved out of the function: there is no value left to free, but
 * its slot still has to be given back. */
static void emit_cleanup_since(Codegen *g, int min_depth, const ScopeItem *moved) {
    size_t local_count = g->local_count;
    for (size_t i = g->defer_count; i > 0; i--) {
        if (g->defers[i - 1].depth < min_depth) break;
        emit_indent(g);
        g->local_count = g->defers[i - 1].local_count;
        emit_expr(g, g->defers[i - 1].call);
        g->local_count = local_count;
        fputs(";\n", g->out);
        if (makes_temps(g->defers[i - 1].call)) emit_release_temps(g, g->handler_depth);
    }
    for (size_t i = g->local_count; i > 0; i--) {
        const ScopeItem *it = &g->locals[i - 1];
        if (it->depth < min_depth) break;
        if (!it->needs_cleanup) continue;
        if (it != moved && emit_drop_open(g, it->type)) {
            if (it->is_gen_slot) {
                fputc('(', g->out);
                emit_type_base(g->out, it->type);
                fputs(" *)ars_gen_deref(", g->out);
                emit_local(g->out, it);
                fputs("));\n", g->out);
            } else {
                fputc('&', g->out);
                emit_local(g->out, it);
                fputs(");\n", g->out);
            }
        }
        if (it->is_gen_slot) {
            emit_indent(g);
            fprintf(g->out, "ars_gen_free(&_ars_gp_%d, ", it->gen_pool_id);
            emit_local(g->out, it);
            fputs(");\n", g->out);
        }
    }
}

static void pop_scope(Codegen *g, bool emit_code) {
    if (emit_code) {
        emit_cleanup_since(g, g->depth, NULL);
    }
    while (g->defer_count > 0 && g->defers[g->defer_count - 1].depth == g->depth) {
        g->defer_count--;
    }
    while (g->local_count > 0 && g->locals[g->local_count - 1].depth == g->depth) {
        g->local_count--;
    }
    g->depth--;
}

/* For each struct: ars_drop_s_X frees what its fields own, ars_move_s_X copies
 * it out and empties those fields in the source, and ars_copy_s_X makes the
 * copy a user of its strings. */
static void emit_struct_helpers(Codegen *g) {
    FILE *out = g->out;
    fputs("static inline void ars_drop_pipe(ArsPipe **p) { ars_pipe_release(*p); *p = NULL; }\n"
          "static inline void ars_dropv_pipe(void *p) { ars_drop_pipe((ArsPipe **)p); }\n", out);
    for (size_t i = 0; i < g->prog->struct_count; i++) {
        const StructDecl *struct_decl = g->prog->structs[i];
        int name_len = (int)struct_decl->name_len;
        fprintf(out, "static inline void ars_drop_s_%.*s(ars_s_%.*s *s);\n"
                     "static inline ars_s_%.*s ars_move_s_%.*s(ars_s_%.*s *s);\n"
                     "static inline ars_s_%.*s ars_copy_s_%.*s(ars_s_%.*s v);\n",
                name_len, struct_decl->name, name_len, struct_decl->name, name_len, struct_decl->name,
                name_len, struct_decl->name, name_len, struct_decl->name, name_len, struct_decl->name,
                name_len, struct_decl->name, name_len, struct_decl->name);
    }
    for (size_t i = 0; i < g->prog->struct_count; i++) {
        const StructDecl *struct_decl = g->prog->structs[i];
        int name_len = (int)struct_decl->name_len;
        fprintf(out, "static inline void ars_drop_s_%.*s(ars_s_%.*s *s) {\n    (void)s;\n",
                name_len, struct_decl->name, name_len, struct_decl->name);
        g->indent = 1;
        for (size_t field_index = 0; field_index < struct_decl->field_count; field_index++) {
            const Field *field = &struct_decl->fields[field_index];
            if (emit_drop_open(g, field->type)) {
                fprintf(out, "&s->%s%.*s);\n", field_prefix(field->name, field->name_len),
                        (int)field->name_len, field->name);
            }
        }
        fprintf(out, "}\nstatic inline ars_s_%.*s ars_move_s_%.*s(ars_s_%.*s *s) {\n    ars_s_%.*s v = *s;\n",
                name_len, struct_decl->name, name_len, struct_decl->name,
                name_len, struct_decl->name, name_len, struct_decl->name);
        for (size_t field_index = 0; field_index < struct_decl->field_count; field_index++) {
            const Field *field = &struct_decl->fields[field_index];
            int field_len = (int)field->name_len;
            const char *prefix = field_prefix(field->name, field->name_len);
            if (field->type->borrow != BORROW_NONE) continue;
            if (field->type->kind == TY_PIPE || field->type->kind == TY_STR) {
                fprintf(out, "    s->%s%.*s = NULL;\n", prefix, field_len, field->name);
            } else if (field->type->kind == TY_STRUCT) {
                fprintf(out, "    v.%s%.*s = ars_move_s_%.*s(&s->%s%.*s);\n", prefix, field_len, field->name,
                        (int)field->type->name_len, field->type->name, prefix, field_len, field->name);
            } else if (move_function(field->type)) {
                fprintf(out, "    v.%s%.*s = %s(&s->%s%.*s);\n", prefix, field_len, field->name,
                        move_function(field->type), prefix, field_len, field->name);
            }
        }
        fprintf(out, "    return v;\n}\nstatic inline ars_s_%.*s ars_copy_s_%.*s(ars_s_%.*s v) {\n",
                name_len, struct_decl->name, name_len, struct_decl->name, name_len, struct_decl->name);
        for (size_t field_index = 0; field_index < struct_decl->field_count; field_index++) {
            const Field *field = &struct_decl->fields[field_index];
            int field_len = (int)field->name_len;
            const char *prefix = field_prefix(field->name, field->name_len);
            if (!holds_strings(g->prog, field->type)) continue;
            if (field->type->kind == TY_STR) {
                fprintf(out, "    ars_str_retain(v.%s%.*s);\n", prefix, field_len, field->name);
            } else {
                fprintf(out, "    v.%s%.*s = ars_copy_s_%.*s(v.%s%.*s);\n", prefix, field_len, field->name,
                        (int)field->type->name_len, field->type->name, prefix, field_len, field->name);
            }
        }
        fputs("    return v;\n}\n", out);
        fprintf(out, "static inline void ars_dropv_s_%.*s(void *p) { ars_drop_s_%.*s((ars_s_%.*s *)p); }\n",
                name_len, struct_decl->name, name_len, struct_decl->name, name_len, struct_decl->name);
    }
    g->indent = 0;
}

/* A zeroed list or map does not know the size of what it holds. */
static bool holds_container(const Program *prog, const TypeRef *type) {
    if (type->borrow != BORROW_NONE) return false;
    if (type->kind != TY_STRUCT) return type->kind == TY_LIST || type->kind == TY_MAP;
    for (size_t i = 0; i < prog->struct_count; i++) {
        const StructDecl *struct_decl = prog->structs[i];
        if (!str_eq(struct_decl->name, struct_decl->name_len, type->name, type->name_len)) continue;
        for (size_t field_index = 0; field_index < struct_decl->field_count; field_index++) {
            if (holds_container(prog, struct_decl->fields[field_index].type)) return true;
        }
    }
    return false;
}

static bool struct_holds_container(const Program *prog, const StructDecl *struct_decl) {
    const TypeRef type = { .kind = TY_STRUCT, .name = struct_decl->name, .name_len = struct_decl->name_len };
    return holds_container(prog, &type);
}

static void emit_empty_list(Codegen *g, const TypeRef *elem);
static void emit_map_new(Codegen *g, const TypeRef *key, const TypeRef *value);
static void write_container_helpers(Codegen *g);

/* ars_empty_s_X makes an X that owns nothing yet but is ready to use. Only for
 * structs with a list or map inside; for the others zero is enough. */
static void emit_empty_struct_helpers(Codegen *g) {
    FILE *out = g->out;
    char *text = NULL;
    size_t text_len = 0;
    g->out = open_memstream(&text, &text_len);
    if (!g->out) {
        fprintf(stderr, "arsenal: out of memory\n");
        exit(1);
    }
    for (size_t i = 0; i < g->prog->struct_count; i++) {
        const StructDecl *struct_decl = g->prog->structs[i];
        if (!struct_holds_container(g->prog, struct_decl)) continue;
        fprintf(g->out, "static inline ars_s_%.*s ars_empty_s_%.*s(void);\n",
                (int)struct_decl->name_len, struct_decl->name, (int)struct_decl->name_len, struct_decl->name);
    }
    for (size_t i = 0; i < g->prog->struct_count; i++) {
        const StructDecl *struct_decl = g->prog->structs[i];
        int name_len = (int)struct_decl->name_len;
        if (!struct_holds_container(g->prog, struct_decl)) continue;
        fprintf(g->out, "static inline ars_s_%.*s ars_empty_s_%.*s(void) {\n"
                        "    ars_s_%.*s v = {0};\n    (void)ars_move_s_%.*s(&v);\n",
                name_len, struct_decl->name, name_len, struct_decl->name,
                name_len, struct_decl->name, name_len, struct_decl->name);
        for (size_t field_index = 0; field_index < struct_decl->field_count; field_index++) {
            const Field *field = &struct_decl->fields[field_index];
            if (!holds_container(g->prog, field->type)) continue;
            fputs("    v.", g->out);
            emit_field_name(g->out, field->name, field->name_len);
            fputs(" = ", g->out);
            if (field->type->kind == TY_LIST) {
                emit_empty_list(g, field->type->elem);
            } else if (field->type->kind == TY_MAP) {
                emit_map_new(g, field->type->key, field->type->elem);
            } else {
                fprintf(g->out, "ars_empty_s_%.*s()", (int)field->type->name_len, field->type->name);
            }
            fputs(";\n", g->out);
        }
        fputs("    return v;\n}\n", g->out);
    }
    if (fclose(g->out) != 0) {
        fprintf(stderr, "arsenal: out of memory\n");
        exit(1);
    }
    g->out = out;
    write_container_helpers(g);
    fwrite(text, 1, text_len, out);
    free(text);
}

static void emit_pipe_helpers(Codegen *g) {
    /* Emit static inline helpers for built-in types and structs. */
    fprintf(g->out,
        "static inline void ars_send_int(ArsPipe *p, ars_int v) { ars_pipe_send(p, &v); }\n"
        "static inline ars_int ars_take_int(ArsPipe *p) { ars_int v = 0; ars_pipe_take(p, &v); return v; }\n"
        "static inline void ars_send_bool(ArsPipe *p, bool v) { ars_pipe_send(p, &v); }\n"
        "static inline bool ars_take_bool(ArsPipe *p) { bool v = false; ars_pipe_take(p, &v); return v; }\n"
        "static inline void ars_send_str(ArsPipe *p, ars_str v) { if (!ars_pipe_send(p, &v)) ars_str_release(v); }\n"
        "static inline ars_str ars_take_str(ArsPipe *p) { ars_str v = ARS_LIT(\"\"); ars_pipe_take(p, &v); return ars_str_temp(v); }\n"
        "static inline void ars_send_pipe(ArsPipe *p, ArsPipe *v) { ars_pipe_retain(v); if (!ars_pipe_send(p, &v)) ars_pipe_release(v); }\n"
        "static inline ArsPipe *ars_take_pipe(ArsPipe *p) { ArsPipe *v = NULL; ars_pipe_take(p, &v); return v; }\n"
        "static inline void ars_push_int(ArsList *l, ars_int v) { ars_list_push(l, &v); }\n"
        "static inline void ars_push_bool(ArsList *l, bool v) { ars_list_push(l, &v); }\n"
        "static inline void ars_push_str(ArsList *l, ars_str v) { ars_list_push(l, &v); }\n"
    );
    for (size_t i = 0; i < g->prog->struct_count; i++) {
        const StructDecl *sd = g->prog->structs[i];
        bool needs_setup = struct_holds_container(g->prog, sd);
        fprintf(g->out,
            "static inline void ars_send_s_%.*s(ArsPipe *p, ars_s_%.*s v) { if (!ars_pipe_send(p, &v)) ars_drop_s_%.*s(&v); }\n"
            "static inline ars_s_%.*s ars_take_s_%.*s(ArsPipe *p) { ars_s_%.*s v = {0}; if (!ars_pipe_take(p, &v)) %s_s_%.*s(%s); return v; }\n"
            "static inline void ars_push_s_%.*s(ArsList *l, ars_s_%.*s v) { ars_list_push(l, &v); }\n",
            (int)sd->name_len, sd->name, (int)sd->name_len, sd->name, (int)sd->name_len, sd->name,
            (int)sd->name_len, sd->name, (int)sd->name_len, sd->name, (int)sd->name_len, sd->name,
            needs_setup ? "v = ars_empty" : "(void)ars_move", (int)sd->name_len, sd->name,
            needs_setup ? "" : "&v",
            (int)sd->name_len, sd->name, (int)sd->name_len, sd->name);
    }
    fputc('\n', g->out);
}

/* Lists, maps, and handles free themselves the same way whatever they hold, so
 * one set of helpers per kind is enough. Written before the first function that
 * needs them. */
static void emit_container_helpers(FILE *out) {
    static const struct { const char *kind; const char *c_type; const char *drop; } kinds[] = {
        {"list", "ArsList", "ars_list_free"}, {"map", "ArsMap", "ars_map_free"},
        {"sock", "ArsSock", "ars_sock_close"}, {"file", "ArsFile", "ars_file_close"},
        {"arena", "ArsArena", "ars_arena_free"}
    };
    fputs("static inline void ars_push_pipe(ArsList *l, ArsPipe *v) { ars_list_push(l, &v); }\n", out);
    for (size_t i = 0; i < sizeof(kinds) / sizeof(kinds[0]); i++) {
        fprintf(out, "static inline void ars_dropv_%s(void *p) { %s((%s *)p); }\n"
                     "static inline void ars_push_%s(ArsList *l, %s v) { ars_list_push(l, &v); }\n",
                kinds[i].kind, kinds[i].drop, kinds[i].c_type, kinds[i].kind, kinds[i].c_type);
    }
    /* Pipes carry only what may go to another task. */
    for (size_t i = 0; i < 3; i++) {
        fprintf(out, "static inline void ars_send_%s(ArsPipe *p, %s v) { if (!ars_pipe_send(p, &v)) %s(&v); }\n",
                kinds[i].kind, kinds[i].c_type, kinds[i].drop);
    }
    fputs("static inline ArsList ars_take_list(ArsPipe *p, ArsList empty) { ars_pipe_take(p, &empty); return empty; }\n"
          "static inline ArsMap ars_take_map(ArsPipe *p, ArsMap empty) { ars_pipe_take(p, &empty); return empty; }\n"
          "static inline ArsSock ars_take_sock(ArsPipe *p) { ArsSock v = { .fd = -1 }; ars_pipe_take(p, &v); return v; }\n\n", out);
}

static void write_container_helpers(Codegen *g) {
    if (!g->uses_container_helpers || g->wrote_container_helpers) return;
    emit_container_helpers(g->out);
    g->wrote_container_helpers = true;
}

/* The end of the helper names for elements of this type, such as ars_push_<key>. */
static void element_key(Codegen *g, char *buf, size_t cap, const TypeRef *elem) {
    const char *kind = NULL;
    switch (elem->kind) {
        case TY_LIST:  kind = "list"; break;
        case TY_MAP:   kind = "map"; break;
        case TY_SOCK:  kind = "sock"; break;
        case TY_FILE:  kind = "file"; break;
        case TY_ARENA: kind = "arena"; break;
        case TY_PIPE:  kind = "pipe"; break;
        default: break;
    }
    if (!kind) {
        emit_type_key(buf, cap, elem);
        return;
    }
    if (elem->kind != TY_PIPE) g->uses_container_helpers = true;
    snprintf(buf, cap, "%s", kind);
}

/* A container whose elements own something is told how to free them:
 *     ars_list_owning(ars_list_new(...), ars_dropv_s_X) */
static bool open_owning(Codegen *g, const TypeRef *elem, const char *wrapper) {
    if (!needs_drop(g->prog, elem)) return false;
    fprintf(g->out, "%s(", wrapper);
    return true;
}

static void close_owning(Codegen *g, const TypeRef *elem) {
    char key[128];
    element_key(g, key, sizeof(key), elem);
    fprintf(g->out, ", ars_dropv_%s)", key);
}

static void open_list_new(Codegen *g, const TypeRef *elem) {
    fputs("ars_list_new(sizeof(", g->out);
    emit_type_base(g->out, elem);
    fputs("), ", g->out);
}

static void emit_empty_list(Codegen *g, const TypeRef *elem) {
    bool owning = open_owning(g, elem, "ars_list_owning");
    open_list_new(g, elem);
    fputs("0)", g->out);
    if (owning) close_owning(g, elem);
}

static void emit_map_new(Codegen *g, const TypeRef *key, const TypeRef *value) {
    bool owning = open_owning(g, value, "ars_map_owning");
    fprintf(g->out, "ars_map_new(%s, sizeof(", key->kind == TY_INT ? "ARS_KEY_INT" : "ARS_KEY_STR");
    emit_type_base(g->out, value);
    fputs("))", g->out);
    if (owning) close_owning(g, value);
}

static void emit_expr(Codegen *g, const Expr *e);

static void emit_str_val(Codegen *g, const Expr *e) {
    FILE *out = g->out;
    const TypeRef *t = e->resolved_type;
    if (t && t->borrow != BORROW_NONE && t->is_gen) {
        fputs(t->borrow == BORROW_VIEW
                  ? "(*((const ars_str *)ars_gen_deref("
                  : "(*((ars_str *)ars_gen_deref(",
              out);
        emit_expr(g, e);
        fputs(")))", out);
    } else if (t && t->borrow != BORROW_NONE) {
        fputs("(*(", out);
        emit_expr(g, e);
        fputs("))", out);
    } else {
        emit_expr(g, e);
    }
}

/* Runtime function that does this arithmetic and stops the program when the
 * result is not a valid int. NULL for other operators. */
static const char *checked_arithmetic(BinOp op) {
    switch (op) {
        case BIN_ADD: return "ars_add";
        case BIN_SUB: return "ars_sub";
        case BIN_MUL: return "ars_mul";
        case BIN_DIV: return "ars_div";
        case BIN_MOD: return "ars_mod";
        default: return NULL;
    }
}

static void emit_bin_op(FILE *out, BinOp op) {
    switch (op) {
        case BIN_EQ:  fputs("==", out); break;
        case BIN_NE:  fputs("!=", out); break;
        case BIN_LT:  fputs("<", out); break;
        case BIN_LE:  fputs("<=", out); break;
        case BIN_GT:  fputs(">", out); break;
        case BIN_GE:  fputs(">=", out); break;
        case BIN_AND: fputs("&&", out); break;
        case BIN_OR:  fputs("||", out); break;
        default: break; /* arithmetic: checked_arithmetic */
    }
}

static void emit_list_ptr(Codegen *g, const Expr *recv) {
    FILE *out = g->out;
    const TypeRef *rt = recv->resolved_type;
    if (rt && rt->borrow != BORROW_NONE && rt->is_gen) {
        fputs(rt->borrow == BORROW_VIEW ? "((const ArsList *)ars_gen_deref(" : "((ArsList *)ars_gen_deref(", out);
        emit_expr(g, recv);
        fputs("))", out);
    } else if (rt && rt->borrow != BORROW_NONE) {
        emit_expr(g, recv);
    } else {
        fputs("&(", out);
        emit_expr(g, recv);
        fputc(')', out);
    }
}

static const Hoist *find_hoist(const Codegen *g, const Expr *expression);

/* A struct that no variable holds, such as the result of a call. */
static bool is_fresh_struct(const Expr *expression) {
    const TypeRef *type = expression->resolved_type;
    if (!type || type->kind != TY_STRUCT || type->borrow != BORROW_NONE) return false;
    if (expression->kind == EXPR_FIELD) return is_fresh_struct(expression->as.field.object);
    return expression->kind == EXPR_CALL || expression->kind == EXPR_STRUCT_LIT;
}

/* Reading this field needs the struct it came from to be cleaned up. */
static bool is_fresh_field(const Codegen *g, const Expr *expression) {
    if (expression->kind != EXPR_FIELD || !is_fresh_struct(expression->as.field.object)) return false;
    const TypeRef *type = expression->resolved_type;
    return type && type->borrow == BORROW_NONE && !type_owns(g->prog, type) &&
           needs_drop(g->prog, expression->as.field.object->resolved_type);
}

/* Does this expression build a value, instead of naming one that is stored? */
static bool builds_value(const Expr *expression) {
    switch (expression->kind) {
        case EXPR_CALL:
        case EXPR_STRUCT_LIT:
        case EXPR_LIST_NEW:
        case EXPR_MAP_NEW:
        case EXPR_PIPE_NEW: return true;
        default: return false;
    }
}

/* The value that no variable holds and that this field or element sits in, or
 * is. NULL if there is none, or if it is in an _ars_t variable already. */
static const Expr *fresh_owner(const Codegen *g, const Expr *place) {
    while (true) {
        const TypeRef *type = place->resolved_type;
        if (!type || type->borrow != BORROW_NONE) return NULL;
        if (place->kind == EXPR_FIELD) place = place->as.field.object;
        else if (place->kind == EXPR_INDEX) place = place->as.index.object;
        else break;
    }
    const TypeRef *type = place->resolved_type;
    if (!builds_value(place) || type->kind == TY_STR || !needs_drop(g->prog, type)) return NULL;
    return find_hoist(g, place) ? NULL : place;
}

/* The same for the value a field or element is read from. */
static const Expr *fresh_source(const Codegen *g, const Expr *expression) {
    if (expression->kind == EXPR_INDEX) return fresh_owner(g, expression->as.index.object);
    if (expression->kind != EXPR_FIELD || is_fresh_field(g, expression)) return NULL;
    return fresh_owner(g, expression->as.field.object);
}

/* A pipe that this expression makes or counts a user for. */
static bool is_fresh_pipe(const Codegen *g, const Expr *expression) {
    const TypeRef *type = expression->resolved_type;
    return type && type->kind == TY_PIPE && type->borrow == BORROW_NONE &&
           (builds_value(expression) || fresh_source(g, expression));
}

/* Emits a string for something that stores it, so it counts as one more user. */
static void emit_stored_str(Codegen *g, const Expr *expression) {
    if (expression->kind != EXPR_STR) {
        bool is_new = expression->kind == EXPR_CALL || expression->kind == EXPR_BINARY ||
                      is_fresh_field(g, expression) || fresh_source(g, expression);
        fputs(is_new ? "ars_str_own(" : "ars_str_retain(", g->out);
    }
    emit_expr(g, expression);
    if (expression->kind != EXPR_STR) fputc(')', g->out);
}

/* Is the value of this expression a saved reference, not a plain pointer? */
static bool gives_saved_reference(const Expr *e) {
    if (!e->resolved_type || e->resolved_type->borrow == BORROW_NONE) return false;
    return e->kind == EXPR_BORROW ? e->as.borrow.emit_gen_ref : e->resolved_type->is_gen;
}

/* The value itself, from a value or any reference to one. */
static void emit_value(Codegen *g, const Expr *e) {
    const TypeRef *type = e->resolved_type;
    if (type->borrow == BORROW_NONE) {
        emit_expr(g, e);
        return;
    }
    fputs("(*", g->out);
    if (gives_saved_reference(e)) {
        fputc('(', g->out);
        emit_pointer_type(g->out, type, type->borrow == BORROW_VIEW);
        fputs(")ars_gen_deref(", g->out);
        emit_expr(g, e);
        fputc(')', g->out);
    } else {
        emit_expr(g, e);
    }
    fputc(')', g->out);
}

static void emit_move_expr(Codegen *g, const Expr *e, const TypeRef *ty) {
    FILE *out = g->out;
    if (find_hoist(g, e)) {
        emit_expr(g, e);
        return;
    }
    if (ty && ty->borrow != BORROW_NONE && !ty->is_gen && gives_saved_reference(e)) {
        fputs("((", out);
        emit_pointer_type(out, ty, ty->borrow == BORROW_VIEW);
        fputs(")ars_gen_deref(", out);
        emit_expr(g, e);
        fputs("))", out);
        return;
    }
    if (ty && ty->kind == TY_STR && ty->borrow == BORROW_NONE) {
        emit_stored_str(g, e);
    } else if (fresh_source(g, e)) {
        emit_expr(g, e);
    } else if (holds_strings(g->prog, ty) &&
               (e->kind == EXPR_INDEX || (e->kind == EXPR_FIELD && !is_fresh_struct(e)))) {
        fprintf(out, "ars_copy_s_%.*s(", (int)ty->name_len, ty->name);
        emit_expr(g, e);
        fputc(')', out);
    } else if (e->kind == EXPR_IDENT && ty && ty->borrow == BORROW_NONE &&
        (move_function(ty) || ty->kind == TY_STRUCT)) {
        if (ty->kind == TY_STRUCT) {
            fprintf(out, "ars_move_s_%.*s(", (int)ty->name_len, ty->name);
        } else {
            fprintf(out, "%s(", move_function(ty));
        }
        if (e->as.ident.is_gen_slot) {
            fputc('(', out);
            emit_type_base(out, ty);
            fputs(" *)ars_gen_deref(", out);
            emit_variable(g, e);
            fputc(')', out);
        } else {
            fputc('&', out);
            emit_variable(g, e);
        }
        fputc(')', out);
    } else if (ty && ty->kind == TY_PIPE && ty->borrow == BORROW_NONE &&
               (e->kind == EXPR_IDENT || e->kind == EXPR_FIELD || e->kind == EXPR_INDEX)) {
        fputs("ars_pipe_retain(", out);
        emit_expr(g, e);
        fputc(')', out);
    } else {
        emit_expr(g, e);
    }
}

/* C does not fix the order in which call arguments and operands run, so one
 * could use a variable another has moved or resized. When that matters, they
 * are evaluated left to right into variables first:
 *     (_ars_t1 = a, _ars_t2 = b, f(_ars_t1, _ars_t2))
 */
static const Hoist *find_hoist(const Codegen *g, const Expr *expression) {
    for (size_t i = g->hoist_count; i > 0; i--) {
        if (g->hoists[i - 1].expression == expression) return &g->hoists[i - 1];
    }
    return NULL;
}

static bool is_literal(const Expr *expression) {
    return expression->kind == EXPR_INT || expression->kind == EXPR_BOOL || expression->kind == EXPR_STR;
}

static bool contains_call(const Expr *expression) {
    if (!expression) return false;
    switch (expression->kind) {
        case EXPR_CALL:
            if (expression->as.call.is_method &&
                str_eq(expression->as.call.method_name, expression->as.call.method_len, "len", 3)) {
                return contains_call(expression->as.call.receiver);
            }
            return true;
        case EXPR_UNARY:  return contains_call(expression->as.unary.operand);
        case EXPR_BINARY: return contains_call(expression->as.binary.left) || contains_call(expression->as.binary.right);
        case EXPR_FIELD:  return contains_call(expression->as.field.object);
        case EXPR_INDEX:  return contains_call(expression->as.index.object) || contains_call(expression->as.index.index);
        case EXPR_STRUCT_LIT:
            for (size_t i = 0; i < expression->as.struct_lit.init_count; i++) {
                if (contains_call(expression->as.struct_lit.inits[i].value)) return true;
            }
            return false;
        case EXPR_PIPE_NEW: return contains_call(expression->as.pipe_new.capacity);
        case EXPR_LIST_NEW: return contains_call(expression->as.list_new.capacity);
        default: return false;
    }
}

static int declare_temp(Codegen *g, const TypeRef *type) {
    int id = ++g->tmp_id;
    fputs("    ", g->declarations);
    emit_type(g->declarations, type);
    fprintf(g->declarations, " _ars_t%d;\n", id);
    return id;
}

/* Emits "_ars_tN = value, " and makes later uses of the expression emit _ars_tN. */
static void hoist(Codegen *g, const Expr *expression, const TypeRef *type, bool move) {
    int id = declare_temp(g, type);
    fprintf(g->out, "_ars_t%d = ", id);
    if (move) {
        emit_move_expr(g, expression, type);
    } else if (type->kind == TY_STR && type->borrow == BORROW_NONE) {
        /* What runs next may replace the variable or element it came from. */
        fputs("ars_str_keep(", g->out);
        emit_expr(g, expression);
        fputc(')', g->out);
    } else {
        emit_expr(g, expression);
    }
    fputs(", ", g->out);
    if (g->hoist_count == g->hoist_cap) {
        g->hoist_cap = g->hoist_cap ? g->hoist_cap * 2 : 8;
        g->hoists = xrealloc(g->hoists, g->hoist_cap * sizeof(Hoist));
    }
    g->hoists[g->hoist_count].expression = expression;
    g->hoists[g->hoist_count].id = id;
    g->hoist_count++;
}

/* Tracks whether a group of expressions needs a fixed order. */
typedef struct OrderCheck {
    size_t values;  /* not literals */
    bool call;
    bool move;
    bool reads;     /* something other than a plain variable or borrow */
} OrderCheck;

static void order_add(OrderCheck *order, const Expr *expression, const TypeRef *type) {
    if (is_literal(expression)) return;
    order->values++;
    if (contains_call(expression)) order->call = true;
    if (expression->kind == EXPR_IDENT) {
        if (type && type->borrow == BORROW_NONE && (move_function(type) || type->kind == TY_STRUCT)) {
            order->move = true;
        }
    } else if (expression->kind != EXPR_BORROW) {
        order->reads = true;
    }
}

static bool order_matters(const OrderCheck *order) {
    return order->values >= 2 && (order->call || (order->move && order->reads));
}

static void end_hoists(Codegen *g, size_t hoist_start) {
    if (g->hoist_count > hoist_start) {
        fputc(')', g->out);
        g->hoist_count = hoist_start;
    }
}

/* Can a string parameter use the caller's string without counting? Only if
 * the function has no way to change where that string is stored. */
static bool borrows_strings(const FnDecl *fn) {
    for (size_t i = 0; i < fn->param_count; i++) {
        const TypeRef *type = fn->params[i].type;
        const TypeRef *inner = type;
        while (inner->kind == TY_LIST || inner->kind == TY_MAP) inner = inner->elem;
        if (type->borrow != BORROW_NONE || inner->kind == TY_STRUCT) return false;
    }
    return true;
}

/* A user function's pipe parameter is borrowed, so it is not retained. */
static bool param_moves(const FnDecl *fn, const TypeRef *type) {
    if (type->borrow != BORROW_NONE) return true;
    if (type->kind == TY_STR) return !borrows_strings(fn);
    return type->kind != TY_PIPE;
}

static bool method_stores_arguments(const Expr *call) {
    const char *name = call->as.call.method_name;
    size_t len = call->as.call.method_len;
    return str_eq(name, len, "push", 4) || str_eq(name, len, "set", 3) || str_eq(name, len, "send", 4);
}

static void emit_drop_temp(Codegen *g, const TypeRef *type, int id) {
    fputs(", ", g->out);
    emit_drop_name(g->out, type);
    fprintf(g->out, "&_ars_t%d)", id);
}

static void use_pipe_once(Codegen *g, const Expr *expression) {
    if (!is_fresh_pipe(g, expression)) return;
    if (g->used_pipe_count == g->used_pipe_cap) {
        g->used_pipe_cap = g->used_pipe_cap ? g->used_pipe_cap * 2 : 8;
        g->used_pipes = xrealloc(g->used_pipes, g->used_pipe_cap * sizeof(Hoist));
    }
    g->used_pipes[g->used_pipe_count].expression = expression;
    g->used_pipes[g->used_pipe_count].id = 0;
    g->used_pipe_count++;
}

/* Finds the pipes that this expression uses without storing them. */
static void find_used_pipes(Codegen *g, const Expr *e) {
    if (e->kind == EXPR_BINARY) {
        use_pipe_once(g, e->as.binary.left);
        use_pipe_once(g, e->as.binary.right);
        return;
    }
    if (e->kind != EXPR_CALL) return;
    if (e->as.call.is_method) {
        const TypeRef *receiver = e->as.call.receiver->resolved_type;
        if (receiver->kind == TY_PIPE && e->as.call.arg_count == 1) use_pipe_once(g, e->as.call.args[0]);
        return;
    }
    const Expr *callee = e->as.call.callee;
    const FnDecl *fn = find_fn(g->prog, callee->as.ident.name, callee->as.ident.len);
    for (size_t i = 0; fn && i < e->as.call.arg_count; i++) {
        if (!param_moves(fn, fn->params[i].type)) use_pipe_once(g, e->as.call.args[i]);
    }
}

/* Values that no variable holds are freed as soon as this expression has used them:
 *     (_ars_t1 = value, _ars_t2 = expression using _ars_t1, free _ars_t1, _ars_t2)
 * Returns false, with nothing emitted, if there are none. */
static bool emit_with_fresh_values(Codegen *g, const Expr *e) {
    const Expr *owner = fresh_source(g, e);
    bool takes_value = owner != NULL;
    if (e->kind == EXPR_CALL && e->as.call.is_method &&
        e->as.call.receiver->resolved_type->kind != TY_STR) {
        owner = fresh_owner(g, e->as.call.receiver);
    }
    size_t first_pipe = g->used_pipe_count;
    find_used_pipes(g, e);
    size_t last_pipe = g->used_pipe_count;
    if (!owner && first_pipe == last_pipe) return false;

    FILE *out = g->out;
    TypeRef result = *e->resolved_type;
    if (e == g->handled) result.can_fail = true;
    const TypeRef *type = &result;
    size_t hoist_start = g->hoist_count;
    int owner_id = 0;
    int result_id = 0;
    fputc('(', out);
    if (owner) {
        hoist(g, owner, owner->resolved_type, true);
        owner_id = g->hoists[hoist_start].id;
    }
    if (type->kind != TY_VOID || type->can_fail) {
        result_id = declare_temp(g, type);
        fprintf(out, "_ars_t%d = ", result_id);
    }
    /* What is read out of the value has to outlive it. */
    if (takes_value && type->borrow == BORROW_NONE) {
        if (type->kind == TY_STR) fputs("ars_str_keep", out);
        else if (type->kind == TY_PIPE) fputs("ars_pipe_retain", out);
        else if (holds_strings(g->prog, type)) fprintf(out, "ars_copy_s_%.*s", (int)type->name_len, type->name);
    }
    fputc('(', out);
    emit_expression(g, e);
    fputc(')', out);
    g->hoist_count = hoist_start;
    for (size_t i = first_pipe; i < last_pipe; i++) {
        emit_drop_temp(g, g->used_pipes[i].expression->resolved_type, g->used_pipes[i].id);
    }
    g->used_pipe_count = first_pipe;
    if (owner) emit_drop_temp(g, owner->resolved_type, owner_id);
    if (result_id) fprintf(out, ", _ars_t%d", result_id);
    fputc(')', out);
    return true;
}

static void emit_expr(Codegen *g, const Expr *e) {
    const Hoist *hoisted = find_hoist(g, e);
    if (hoisted) {
        fprintf(g->out, "_ars_t%d", hoisted->id);
        return;
    }
    for (size_t i = 0; i < g->used_pipe_count; i++) {
        if (g->used_pipes[i].expression != e || g->used_pipes[i].id) continue;
        g->used_pipes[i].id = declare_temp(g, e->resolved_type);
        fprintf(g->out, "(_ars_t%d = ", g->used_pipes[i].id);
        emit_expr(g, e);
        fputc(')', g->out);
        return;
    }
    if (!emit_with_fresh_values(g, e)) emit_expression(g, e);
}

static void emit_expression(Codegen *g, const Expr *e) {
    FILE *out = g->out;
    size_t hoist_start = g->hoist_count;
    switch (e->kind) {
        case EXPR_INT:
            /* C has no literal for the smallest number. */
            if (e->as.int_val == INT64_MIN) fputs("(-9223372036854775807LL - 1)", out);
            else fprintf(out, "%lldLL", (long long)e->as.int_val);
            break;
        case EXPR_BOOL:
            fputs(e->as.bool_val ? "true" : "false", out);
            break;
        case EXPR_STR:
            fputs("ARS_LIT(\"", out);
            for (size_t i = 0; i < e->as.str_val.len; i++) {
                unsigned char ch = (unsigned char)e->as.str_val.ptr[i];
                if (ch == '\\') {
                    /* The parser checked this escape: copy both characters. */
                    fputc('\\', out);
                    fputc(e->as.str_val.ptr[++i], out);
                } else if (ch == '?') {
                    fputs("\\?", out); /* prevent C11 trigraph expansion (e.g. ??/) */
                } else if (ch == '\r') {
                    fputs("\\r", out);
                } else if (ch == '\0') {
                    fputs("\\0", out);
                } else {
                    fputc((int)ch, out);
                }
            }
            fputs("\")", out);
            break;
        case EXPR_IDENT:
            if (e->as.ident.is_gen_slot) {
                fputs("(*((", out);
                emit_type_base(out, e->resolved_type);
                fputs(" *)ars_gen_deref(", out);
                emit_variable(g, e);
                fputs(")))", out);
            } else {
                emit_variable(g, e);
            }
            break;
        case EXPR_BORROW: {
            const Expr *t = e->as.borrow.target;
            if (e->as.borrow.emit_gen_ref) {
                /* Target is already an ArsGenRef (gen slot local or gen param). */
                emit_variable(g, t);
            } else if (e->as.borrow.target_is_gen_slot || e->as.borrow.target_is_gen_param) {
                /* Non-escaping call site borrowing a gen-backed var/param: check once & pass raw ptr. */
                fputs("((", out);
                emit_pointer_type(out, t->resolved_type, e->as.borrow.kind == BORROW_VIEW);
                fputs(")ars_gen_deref(", out);
                emit_variable(g, t);
                fputs("))", out);
            } else if (t->resolved_type && t->resolved_type->borrow != BORROW_NONE) {
                /* Already a raw pointer (re-borrowing a non-escaping borrow param). */
                emit_variable(g, t);
            } else {
                fputs("&(", out);
                emit_variable(g, t);
                fputc(')', out);
            }
            break;
        }
        case EXPR_UNARY:
            if (e->as.unary.op == UN_NEG) {
                /* Only the smallest number has no opposite. */
                const Expr *operand = e->as.unary.operand;
                bool is_safe = operand->kind == EXPR_INT && operand->as.int_val != INT64_MIN;
                fputs(is_safe ? "-(" : "ars_sub(0, ", out);
            } else {
                fputs("!(", out);
            }
            emit_expr(g, e->as.unary.operand);
            fputc(')', out);
            break;
        case EXPR_BINARY:
            if (e->as.binary.op != BIN_AND && e->as.binary.op != BIN_OR) {
                const Expr *left = e->as.binary.left;
                const Expr *right = e->as.binary.right;
                OrderCheck order = {0};
                order_add(&order, left, NULL);
                order_add(&order, right, NULL);
                if (order_matters(&order)) {
                    fputc('(', out);
                    hoist(g, left, left->resolved_type, false);
                    hoist(g, right, right->resolved_type, false);
                }
            }
            if (e->as.binary.left->resolved_type &&
                e->as.binary.left->resolved_type->kind == TY_STR) {
                if (e->as.binary.op == BIN_ADD) {
                    fputs("ars_str_concat(", out);
                    emit_expr(g, e->as.binary.left);
                    fputs(", ", out);
                    emit_expr(g, e->as.binary.right);
                    fputc(')', out);
                    break;
                }
                if (e->as.binary.op == BIN_EQ || e->as.binary.op == BIN_NE) {
                    if (e->as.binary.op == BIN_NE) fputc('!', out);
                    fputs("ars_str_eq(", out);
                    emit_str_val(g, e->as.binary.left);
                    fputs(", ", out);
                    emit_str_val(g, e->as.binary.right);
                    fputc(')', out);
                    break;
                }
            }
            const char *checked = checked_arithmetic(e->as.binary.op);
            if (checked) {
                fprintf(out, "%s(", checked);
                emit_expr(g, e->as.binary.left);
                fputs(", ", out);
                emit_expr(g, e->as.binary.right);
                fputc(')', out);
                break;
            }
            fputc('(', out);
            emit_value(g, e->as.binary.left);
            fputc(' ', out);
            emit_bin_op(out, e->as.binary.op);
            fputc(' ', out);
            emit_value(g, e->as.binary.right);
            fputc(')', out);
            break;
        case EXPR_FIELD: {
            const Expr *obj = e->as.field.object;
            if (is_fresh_field(g, e)) {
                /* (_ars_t1 = object, _ars_t2 = its field, drop _ars_t1, _ars_t2) */
                int object_id = ++g->tmp_id;
                int field_id = ++g->tmp_id;
                const TypeRef *struct_type = obj->resolved_type;
                const TypeRef *field_type = e->resolved_type;
                fputs("    ", g->declarations);
                emit_type(g->declarations, struct_type);
                fprintf(g->declarations, " _ars_t%d;\n    ", object_id);
                emit_type(g->declarations, field_type);
                fprintf(g->declarations, " _ars_t%d;\n", field_id);
                fprintf(out, "(_ars_t%d = ", object_id);
                emit_move_expr(g, obj, struct_type);
                fprintf(out, ", _ars_t%d = ", field_id);
                if (field_type->kind == TY_STR) {
                    fputs("ars_str_keep", out);
                } else if (holds_strings(g->prog, field_type)) {
                    fprintf(out, "ars_copy_s_%.*s", (int)field_type->name_len, field_type->name);
                }
                fprintf(out, "(_ars_t%d.%s%.*s), ars_drop_s_%.*s(&_ars_t%d), _ars_t%d)", object_id,
                        field_prefix(e->as.field.name, e->as.field.len), (int)e->as.field.len, e->as.field.name,
                        (int)struct_type->name_len, struct_type->name, object_id, field_id);
            } else if (obj->resolved_type && obj->resolved_type->borrow != BORROW_NONE && obj->resolved_type->is_gen) {
                fputs("((", out);
                if (obj->resolved_type->borrow == BORROW_VIEW) fputs("const ", out);
                emit_type_base(out, obj->resolved_type);
                fputs(" *)ars_gen_deref(", out);
                emit_expr(g, obj);
                fputs("))->", out);
                emit_field_name(out, e->as.field.name, e->as.field.len);
            } else {
                bool is_ptr = (obj->resolved_type && obj->resolved_type->borrow != BORROW_NONE);
                /* In C, &(x)->field means the address of the field. */
                bool is_address = obj->kind == EXPR_BORROW;
                if (is_address) fputc('(', out);
                emit_expr(g, obj);
                if (is_address) fputc(')', out);
                fputs(is_ptr ? "->" : ".", out);
                emit_field_name(out, e->as.field.name, e->as.field.len);
            }
            break;
        }
        case EXPR_INDEX: {
            const Expr *obj = e->as.index.object;
            const TypeRef *ot = obj->resolved_type;
            fputs("(*((", out);
            emit_type_base(out, ot->elem);
            fputs(" *)", out);
            /* The index may resize the list that holds obj: run it first. */
            if (obj->kind != EXPR_IDENT && contains_call(e->as.index.index)) {
                fputc('(', out);
                hoist(g, e->as.index.index, e->as.index.index->resolved_type, false);
            }
            fputs("ars_list_at(", out);
            emit_list_ptr(g, obj);
            fputs(", ", out);
            emit_expr(g, e->as.index.index);
            fputc(')', out);
            end_hoists(g, hoist_start);
            fputs("))", out);
            break;
        }
        case EXPR_MAP_NEW:
            emit_map_new(g, e->as.map_new.key_type, e->as.map_new.val_type);
            break;
        case EXPR_LIST_NEW: {
            bool owning = open_owning(g, e->as.list_new.elem_type, "ars_list_owning");
            open_list_new(g, e->as.list_new.elem_type);
            if (e->as.list_new.capacity) {
                fputs("(size_t)(", out);
                emit_expr(g, e->as.list_new.capacity);
                fputc(')', out);
            } else {
                fputs("0", out);
            }
            fputc(')', out);
            if (owning) close_owning(g, e->as.list_new.elem_type);
            break;
        }
        case EXPR_STRUCT_LIT: {
            OrderCheck order = {0};
            for (size_t i = 0; i < e->as.struct_lit.init_count; i++) {
                const Expr *value = e->as.struct_lit.inits[i].value;
                order_add(&order, value, value->resolved_type);
            }
            if (order_matters(&order)) {
                fputc('(', out);
                for (size_t i = 0; i < e->as.struct_lit.init_count; i++) {
                    const Expr *value = e->as.struct_lit.inits[i].value;
                    if (!is_literal(value)) hoist(g, value, value->resolved_type, true);
                }
            }
            fprintf(out, "(ars_s_%.*s){", (int)e->as.struct_lit.name_len, e->as.struct_lit.name);
            if (e->as.struct_lit.init_count == 0) fputc('0', out);
            for (size_t i = 0; i < e->as.struct_lit.init_count; i++) {
                if (i > 0) fputs(", ", out);
                const FieldInit *fi = &e->as.struct_lit.inits[i];
                fputc('.', out);
                emit_field_name(out, fi->name, fi->name_len);
                fputs(" = ", out);
                emit_move_expr(g, fi->value, fi->value->resolved_type);
            }
            fputc('}', out);
            break;
        }
        case EXPR_ARENA_NEW:
            fputs("ars_arena_new(0)", out);
            break;
        case EXPR_PIPE_NEW: {
            bool owning = open_owning(g, e->as.pipe_new.elem_type, "ars_pipe_owning");
            fputs("ars_pipe_new(sizeof(", out);
            emit_type_base(out, e->as.pipe_new.elem_type);
            fputs("), ", out);
            if (e->as.pipe_new.capacity) {
                emit_expr(g, e->as.pipe_new.capacity);
            } else {
                fputs("16", out);
            }
            fputc(')', out);
            if (owning) close_owning(g, e->as.pipe_new.elem_type);
            break;
        }
        case EXPR_CALL: {
            if (e->as.call.is_method) {
                const Expr *recv = e->as.call.receiver;
                const TypeRef *rt = recv->resolved_type;
                /* Arguments may resize the list that holds recv: run them first. */
                bool argument_has_call = false;
                for (size_t i = 0; i < e->as.call.arg_count; i++) {
                    if (contains_call(e->as.call.args[i])) argument_has_call = true;
                }
                if (argument_has_call) {
                    fputc('(', out);
                    for (size_t i = 0; i < e->as.call.arg_count; i++) {
                        const Expr *argument = e->as.call.args[i];
                        if (is_literal(argument)) continue;
                        hoist(g, argument, argument->resolved_type,
                              argument->resolved_type->kind != TY_PIPE &&
                                  (argument->resolved_type->kind != TY_STR || method_stores_arguments(e)));
                    }
                }
                if (rt->kind == TY_LIST) {
                    if (str_eq(e->as.call.method_name, e->as.call.method_len, "len", 3)) {
                        fputs("ars_list_len(", out);
                        emit_list_ptr(g, recv);
                        fputc(')', out);
                    } else if (str_eq(e->as.call.method_name, e->as.call.method_len, "push", 4)) {
                        char pkey[128];
                        element_key(g, pkey, sizeof(pkey), rt->elem);
                        if (rt->elem->kind == TY_PIPE) g->uses_container_helpers = true;
                        fprintf(out, "ars_push_%s(", pkey);
                        emit_list_ptr(g, recv);
                        fputs(", ", out);
                        emit_move_expr(g, e->as.call.args[0], rt->elem);
                        fputc(')', out);
                    }
                    break;
                }
                if (rt->kind == TY_STR) {
                    if (str_eq(e->as.call.method_name, e->as.call.method_len, "len", 3)) {
                        fputs("ars_str_len(", out);
                        emit_str_val(g, recv);
                        fputc(')', out);
                    }
                    break;
                }
                if (rt->kind == TY_MAP) {
                    const char *mn = e->as.call.method_name;
                    size_t ml = e->as.call.method_len;
                    const char *ks = (rt->key->kind == TY_INT) ? "int" : "str";
                    char vkey[128];
                    emit_type_key(vkey, sizeof(vkey), rt->elem);
                    if (str_eq(mn, ml, "len", 3)) {
                        fputs("ars_map_len(", out);
                    } else if (str_eq(mn, ml, "has", 3)) {
                        fprintf(out, "ars_map_has_%s(", ks);
                    } else if (str_eq(mn, ml, "del", 3)) {
                        fprintf(out, "ars_map_del_%s(", ks);
                    } else if (str_eq(mn, ml, "set", 3)) {
                        fprintf(out, "ars_map_set_%s_%s(", ks, vkey);
                    } else if (str_eq(mn, ml, "get", 3)) {
                        fprintf(out, "ars_map_get_%s_%s(", ks, vkey);
                    }
                    if (rt->borrow != BORROW_NONE && rt->is_gen) {
                        fputs(rt->borrow == BORROW_VIEW ? "((const ArsMap *)ars_gen_deref(" : "((ArsMap *)ars_gen_deref(", out);
                        emit_expr(g, recv);
                        fputs("))", out);
                    } else if (rt->borrow != BORROW_NONE) {
                        emit_expr(g, recv);
                    } else {
                        fputs("&(", out);
                        emit_expr(g, recv);
                        fputc(')', out);
                    }
                    for (size_t i = 0; i < e->as.call.arg_count; i++) {
                        fputs(", ", out);
                        if (method_stores_arguments(e)) {
                            emit_move_expr(g, e->as.call.args[i], e->as.call.args[i]->resolved_type);
                        } else {
                            emit_expr(g, e->as.call.args[i]);
                        }
                    }
                    fputc(')', out);
                    break;
                }
                if (rt->kind == TY_SOCK) {
                    const char *mn = e->as.call.method_name;
                    size_t ml = e->as.call.method_len;
                    const char *fn_name = NULL;
                    if (str_eq(mn, ml, "accept", 6)) fn_name = "ars_sock_accept";
                    else if (str_eq(mn, ml, "read", 4)) fn_name = "ars_sock_read";
                    else if (str_eq(mn, ml, "write", 5)) fn_name = "ars_sock_write";
                    else if (str_eq(mn, ml, "close", 5)) fn_name = "ars_sock_close";
                    if (fn_name) {
                        fprintf(out, "%s(", fn_name);
                        if (rt->borrow != BORROW_NONE && rt->is_gen) {
                            fputs("(ArsSock *)ars_gen_deref(", out);
                            emit_expr(g, recv);
                            fputc(')', out);
                        } else if (rt->borrow != BORROW_NONE) {
                            /* Using a handle does not change which one it is. */
                            if (rt->borrow == BORROW_VIEW) fputs("(ArsSock *)", out);
                            emit_expr(g, recv);
                        } else {
                            fputs("&(", out);
                            emit_expr(g, recv);
                            fputc(')', out);
                        }
                        if (e->as.call.arg_count == 1) {
                            fputs(", ", out);
                            emit_expr(g, e->as.call.args[0]);
                        }
                        fputc(')', out);
                    }
                    break;
                }
                if (rt->kind == TY_FILE) {
                    const char *mn = e->as.call.method_name;
                    size_t ml = e->as.call.method_len;
                    const char *fn_name = NULL;
                    if (str_eq(mn, ml, "read_line", 9)) fn_name = "ars_file_read_line";
                    else if (str_eq(mn, ml, "read_all", 8)) fn_name = "ars_file_read_all";
                    else if (str_eq(mn, ml, "write", 5)) fn_name = "ars_file_write_handle";
                    else if (str_eq(mn, ml, "close", 5)) fn_name = "ars_file_close";
                    if (fn_name) {
                        fprintf(out, "%s(", fn_name);
                        if (rt->borrow != BORROW_NONE && rt->is_gen) {
                            fputs("(ArsFile *)ars_gen_deref(", out);
                            emit_expr(g, recv);
                            fputc(')', out);
                        } else if (rt->borrow != BORROW_NONE) {
                            /* Using a handle does not change which one it is. */
                            if (rt->borrow == BORROW_VIEW) fputs("(ArsFile *)", out);
                            emit_expr(g, recv);
                        } else {
                            fputs("&(", out);
                            emit_expr(g, recv);
                            fputc(')', out);
                        }
                        if (e->as.call.arg_count == 1) {
                            fputs(", ", out);
                            emit_expr(g, e->as.call.args[0]);
                        }
                        fputc(')', out);
                    }
                    break;
                }
                if (rt->kind != TY_PIPE) break;
                char key[128];
                element_key(g, key, sizeof(key), rt->elem);
                if (str_eq(e->as.call.method_name, e->as.call.method_len, "send", 4)) {
                    fprintf(out, "ars_send_%s(", key);
                    emit_value(g, recv);
                    fputs(", ", out);
                    if (rt->elem->kind == TY_PIPE) {
                        emit_expr(g, e->as.call.args[0]); /* ars_send_pipe retains it */
                    } else {
                        emit_move_expr(g, e->as.call.args[0], rt->elem);
                    }
                    fputc(')', out);
                } else if (str_eq(e->as.call.method_name, e->as.call.method_len, "take", 4)) {
                    fprintf(out, "ars_take_%s(", key);
                    emit_value(g, recv);
                    /* What a closed pipe gives: an empty value of the right type. */
                    if (rt->elem->kind == TY_LIST) {
                        fputs(", ", out);
                        emit_empty_list(g, rt->elem->elem);
                    } else if (rt->elem->kind == TY_MAP) {
                        fputs(", ", out);
                        emit_map_new(g, rt->elem->key, rt->elem->elem);
                    }
                    fputc(')', out);
                } else if (str_eq(e->as.call.method_name, e->as.call.method_len, "close", 5)) {
                    fputs("ars_pipe_close(", out);
                    emit_value(g, recv);
                    fputc(')', out);
                }
                break;
            }
            const Expr *callee = e->as.call.callee;
            if (callee->kind == EXPR_IDENT &&
                str_eq(callee->as.ident.name, callee->as.ident.len, "print", 5)) {
                const Expr *arg = e->as.call.args[0];
                const TypeRef *at = arg->resolved_type;
                if (at->kind == TY_INT) fputs("ars_print_int(", out);
                else if (at->kind == TY_BOOL) fputs("ars_print_bool(", out);
                else fputs("ars_print_str(", out);
                if (at->borrow != BORROW_NONE && at->is_gen) {
                    fputs("(*((", out);
                    if (at->borrow == BORROW_VIEW) fputs("const ", out);
                    emit_type_base(out, at);
                    fputs(" *)ars_gen_deref(", out);
                    emit_expr(g, arg);
                    fputs(")))", out);
                } else if (at->borrow != BORROW_NONE) {
                    fputs("(*(", out);
                    emit_expr(g, arg);
                    fputs("))", out);
                } else {
                    emit_expr(g, arg);
                }
                fputc(')', out);
                break;
            }
            if (callee->kind == EXPR_IDENT) {
                const char *nm = callee->as.ident.name;
                size_t nl = callee->as.ident.len;
                const char *rt_fn = NULL;
                if (str_eq(nm, nl, "read_file", 9)) rt_fn = "ars_file_read";
                else if (str_eq(nm, nl, "tcp_listen", 10)) rt_fn = "ars_tcp_listen";
                else if (str_eq(nm, nl, "tcp_connect", 11)) rt_fn = "ars_tcp_connect";
                else if (str_eq(nm, nl, "open_file", 9)) rt_fn = "ars_file_open";
                else if (str_eq(nm, nl, "write_file", 10)) rt_fn = "ars_file_write";
                else if (str_eq(nm, nl, "append_file", 11)) rt_fn = "ars_file_append";
                else if (str_eq(nm, nl, "file_exists", 11)) rt_fn = "ars_file_exists";
                else if (str_eq(nm, nl, "remove_file", 11)) rt_fn = "ars_file_remove";
                if (rt_fn) {
                    OrderCheck order = {0};
                    for (size_t i = 0; i < e->as.call.arg_count; i++) {
                        order_add(&order, e->as.call.args[i], NULL);
                    }
                    if (order_matters(&order)) {
                        fputc('(', out);
                        for (size_t i = 0; i < e->as.call.arg_count; i++) {
                            const Expr *argument = e->as.call.args[i];
                            if (!is_literal(argument)) hoist(g, argument, argument->resolved_type, false);
                        }
                    }
                    fprintf(out, "%s(", rt_fn);
                    for (size_t i = 0; i < e->as.call.arg_count; i++) {
                        if (i > 0) fputs(", ", out);
                        emit_expr(g, e->as.call.args[i]);
                    }
                    fputc(')', out);
                    break;
                }
            }
            const FnDecl *cfn = find_fn(g->prog, callee->as.ident.name, callee->as.ident.len);
            OrderCheck order = {0};
            for (size_t i = 0; cfn && i < e->as.call.arg_count; i++) {
                order_add(&order, e->as.call.args[i], cfn->params[i].type);
            }
            if (order_matters(&order)) {
                fputc('(', out);
                for (size_t i = 0; i < e->as.call.arg_count; i++) {
                    const TypeRef *param_type = cfn->params[i].type;
                    const Expr *argument = e->as.call.args[i];
                    if (!is_literal(argument)) hoist(g, argument, param_type, param_moves(cfn, param_type));
                }
            }
            fprintf(out, "ars_fn_%.*s(", (int)callee->as.ident.len, callee->as.ident.name);
            for (size_t i = 0; i < e->as.call.arg_count; i++) {
                if (i > 0) fputs(", ", out);
                if (cfn && i < cfn->param_count && param_moves(cfn, cfn->params[i].type)) {
                    emit_move_expr(g, e->as.call.args[i], cfn->params[i].type);
                } else {
                    emit_expr(g, e->as.call.args[i]);
                }
            }
            fputc(')', out);
            break;
        }
    }
    end_hoists(g, hoist_start);
}

static void emit_spawn_helpers_stmt(Codegen *g, const Stmt *s);

static void emit_spawn_helpers_block(Codegen *g, const Block *b) {
    if (!b) return;
    for (size_t i = 0; i < b->count; i++) {
        emit_spawn_helpers_stmt(g, b->stmts[i]);
    }
}

static void emit_spawn_helpers_stmt(Codegen *g, const Stmt *s) {
    if (!s) return;
    switch (s->kind) {
        case STMT_LET:
        case STMT_VAR:
            emit_spawn_helpers_block(g, s->as.var_decl.err_block);
            break;
        case STMT_IF:
            emit_spawn_helpers_block(g, s->as.if_stmt.then_block);
            emit_spawn_helpers_block(g, s->as.if_stmt.else_block);
            break;
        case STMT_WHILE:
            emit_spawn_helpers_block(g, s->as.while_stmt.body);
            break;
        case STMT_BLOCK:
            emit_spawn_helpers_block(g, s->as.block_stmt.block);
            break;
        case STMT_SPAWN: {
            const Expr *call = s->as.spawn_stmt.call;
            const FnDecl *fn = find_fn(g->prog, call->as.call.callee->as.ident.name,
                                       call->as.call.callee->as.ident.len);
            int id = s->as.spawn_stmt.spawn_id;
            fprintf(g->out, "typedef struct ars_spawn_ctx_%d {\n", id);
            if (fn->param_count == 0) {
                fputs("    int _unused;\n", g->out);
            } else {
                for (size_t i = 0; i < fn->param_count; i++) {
                    fputs("    ", g->out);
                    emit_type_base(g->out, fn->params[i].type);
                    fprintf(g->out, " a%zu;\n", i);
                }
            }
            fprintf(g->out, "} ars_spawn_ctx_%d;\n", id);
            fprintf(g->out, "static void ars_spawn_tramp_%d(void *_raw) {\n", id);
            fprintf(g->out, "    ars_spawn_ctx_%d *ctx = (ars_spawn_ctx_%d *)_raw;\n", id, id);
            fprintf(g->out, "    ars_fn_%.*s(", (int)fn->name_len, fn->name);
            for (size_t i = 0; i < fn->param_count; i++) {
                if (i > 0) fputs(", ", g->out);
                fprintf(g->out, "ctx->a%zu", i);
            }
            fputs(");\n", g->out);
            for (size_t i = 0; i < fn->param_count; i++) {
                if (fn->params[i].type->kind == TY_PIPE) {
                    fprintf(g->out, "    ars_pipe_release(ctx->a%zu);\n", i);
                } else if (fn->params[i].type->kind == TY_STR && borrows_strings(fn)) {
                    fprintf(g->out, "    ars_str_release(ctx->a%zu);\n", i);
                }
            }
            fputs("    free(ctx);\n}\n\n", g->out);
            break;
        }
        default:
            break;
    }
}

static void emit_block(Codegen *g, const Block *b);

/* Cleans up before 'break' or 'continue', including the error message when that
 * leaves an 'else err' block. */
static void emit_loop_exit(Codegen *g) {
    size_t loop = g->loop_count - 1;
    emit_cleanup_since(g, g->loop_depths[loop], NULL);
    if (g->handler_depth > g->loop_handlers[loop]) emit_release_temps(g, g->loop_handlers[loop]);
}

static bool returns_str(const FnDecl *fn) {
    return fn->ret_type->kind == TY_STR && fn->ret_type->borrow == BORROW_NONE;
}

static void emit_stmt(Codegen *g, const Stmt *s) {
    FILE *out = g->out;
    switch (s->kind) {
        case STMT_LET:
        case STMT_VAR: {
            const TypeRef *ty = s->as.var_decl.type ? s->as.var_decl.type
                                                    : s->as.var_decl.init->resolved_type;
            ScopeItem local = new_local(g, s->as.var_decl.name, s->as.var_decl.name_len, ty);
            local.is_gen_slot = s->as.var_decl.is_gen_slot;
            local.gen_pool_id = s->as.var_decl.gen_pool_id;
            if (s->as.var_decl.err_block) {
                int rid = ++g->tmp_id;
                char rkey[128];
                emit_type_key(rkey, sizeof(rkey), s->as.var_decl.init->resolved_type);
                emit_indent(g);
                fprintf(out, "ars_res_%s _ars_res_%d = ", rkey, rid);
                g->handled = s->as.var_decl.init;
                emit_expr(g, s->as.var_decl.init);
                g->handled = NULL;
                fputs(";\n", out);
                emit_indent(g);
                fprintf(out, "if (_ars_res_%d.is_err) {\n", rid);
                g->indent++;
                g->uses_temps = true;
                g->handler_depth++;
                emit_indent(g);
                fprintf(out, "const size_t _ars_temps_%d = ars_temps_mark(); /* keeps the error message */\n",
                        g->handler_depth);
                emit_indent(g);
                size_t outer_count = g->local_count;
                ScopeItem message = new_local(g, s->as.var_decl.err_name, s->as.var_decl.err_name_len,
                                              &message_type);
                message.needs_cleanup = false;
                fputs("ars_str ", out);
                emit_local(out, &message);
                fprintf(out, " = _ars_res_%d.as.err;\n", rid);
                emit_indent(g);
                fputs("(void)", out);
                emit_local(out, &message);
                fputs(";\n", out);
                push_local(g, message);
                if (s->as.var_decl.err_is_gen_slot) move_to_slot(g, &message, &message_type, true);
                emit_block(g, s->as.var_decl.err_block);
                g->local_count = outer_count;
                g->handler_depth--;
                g->indent--;
                emit_indent(g);
                fputs("}\n", out);

                emit_indent(g);
                if (local.is_gen_slot) {
                    fputs("ArsGenRef ", out);
                    emit_local(out, &local);
                    fprintf(out, " = ars_gen_alloc(&_ars_gp_%d);\n", local.gen_pool_id);
                    emit_indent(g);
                    fputs("*((", out);
                    emit_type_base(out, ty);
                    fputs(" *)ars_gen_deref(", out);
                    emit_local(out, &local);
                    fprintf(out, ")) = %s(_ars_res_%d.as.ok);\n",
                            ty->kind == TY_STR ? "ars_str_own" : "", rid);
                } else {
                    emit_type_ok(out, ty);
                    fputc(' ', out);
                    emit_local(out, &local);
                    fprintf(out, " = %s(_ars_res_%d.as.ok);\n",
                            ty->kind == TY_STR && ty->borrow == BORROW_NONE ? "ars_str_own" : "", rid);
                }
                push_local(g, local);
                emit_release_temps(g, g->handler_depth);
                break;
            }
            emit_indent(g);
            if (local.is_gen_slot) {
                fputs("ArsGenRef ", out);
                emit_local(out, &local);
                fprintf(out, " = ars_gen_alloc(&_ars_gp_%d);\n", local.gen_pool_id);
                emit_indent(g);
                fputs("*((", out);
                emit_type_base(out, ty);
                fputs(" *)ars_gen_deref(", out);
                emit_local(out, &local);
                fputs(")) = ", out);
            } else {
                emit_type(out, ty);
                fputc(' ', out);
                emit_local(out, &local);
                fputs(" = ", out);
            }
            emit_move_expr(g, s->as.var_decl.init, ty);
            fputs(";\n", out);
            push_local(g, local);
            if (makes_temps(s->as.var_decl.init)) emit_release_temps(g, g->handler_depth);
            break;
        }

        case STMT_ASSIGN: {
            const Expr *tgt = s->as.assign.target;
            const TypeRef *tt = tgt->resolved_type;
            const Expr *fresh_target = fresh_source(g, tgt);
            size_t target_hoist = g->hoist_count;
            if (fresh_target) {
                emit_indent(g);
                hoist(g, fresh_target, fresh_target->resolved_type, true);
                fputs("(void)0;\n", out);
            }
            if (tt && tt->borrow == BORROW_NONE && (drop_function(tt) || tt->kind == TY_STRUCT)) {
                /* Build the new value first, then free the old one in place. */
                int tmp = ++g->tmp_id;
                emit_indent(g);
                emit_type(out, tt);
                fprintf(out, " _ars_asg_%d = ", tmp);
                emit_move_expr(g, s->as.assign.value, tt);
                fputs(";\n", out);
                emit_indent(g);
                emit_type(out, tt);
                fprintf(out, " *_ars_dst_%d = &(", tmp);
                emit_expr(g, tgt);
                fputs(");\n", out);
                emit_drop_open(g, tt);
                fprintf(out, "_ars_dst_%d);\n", tmp);
                emit_indent(g);
                fprintf(out, "*_ars_dst_%d = _ars_asg_%d;\n", tmp, tmp);
            } else {
                size_t hoist_start = g->hoist_count;
                emit_indent(g);
                /* The value may resize the list that holds the target: run it first. */
                if (tgt->kind != EXPR_IDENT && contains_call(s->as.assign.value)) {
                    fputc('(', out);
                    hoist(g, s->as.assign.value, tt, true);
                }
                emit_expr(g, tgt);
                fputs(" = ", out);
                emit_move_expr(g, s->as.assign.value, tt);
                end_hoists(g, hoist_start);
                fputs(";\n", out);
            }
            if (fresh_target) {
                emit_drop_open(g, fresh_target->resolved_type);
                fprintf(out, "&_ars_t%d);\n", g->hoists[target_hoist].id);
                g->hoist_count = target_hoist;
            }
            if (makes_temps(s->as.assign.value) || makes_temps(tgt)) emit_release_temps(g, g->handler_depth);
            break;
        }

        case STMT_EXPR: {
            const TypeRef *result_type = s->as.expr.expr->resolved_type;
            int unused = 0;
            emit_indent(g);
            if (result_type && result_type->kind != TY_STR && needs_drop(g->prog, result_type) &&
                (builds_value(s->as.expr.expr) ||
                 (fresh_source(g, s->as.expr.expr) &&
                  (result_type->kind == TY_PIPE || !type_owns(g->prog, result_type))))) {
                unused = ++g->tmp_id;
                emit_type(out, result_type);
                fprintf(out, " _ars_unused_%d = ", unused);
            }
            emit_expr(g, s->as.expr.expr);
            fputs(";\n", out);
            if (unused) {
                emit_drop_open(g, result_type);
                fprintf(out, "&_ars_unused_%d);\n", unused);
            }
            if (makes_temps(s->as.expr.expr)) emit_release_temps(g, g->handler_depth);
            break;
        }

        case STMT_RETURN:
            if (g->cur_fn->ret_type->can_fail) {
                char rkey[128];
                emit_type_key(rkey, sizeof(rkey), g->cur_fn->ret_type);
                const Expr *rv = s->as.ret.value;
                bool is_fail = (rv->kind == EXPR_CALL && !rv->as.call.is_method &&
                                rv->as.call.callee->kind == EXPR_IDENT &&
                                str_eq(rv->as.call.callee->as.ident.name,
                                       rv->as.call.callee->as.ident.len, "fail", 4));
                int id = ++g->tmp_id;
                if (is_fail) {
                    emit_indent(g);
                    fprintf(out, "ars_str _ars_err_%d = ", id);
                    emit_stored_str(g, rv->as.call.args[0]);
                    fputs(";\n", out);
                    emit_cleanup_since(g, 1, NULL);
                    emit_release_temps(g, 0);
                    emit_indent(g);
                    fprintf(out, "return (ars_res_%s){ .is_err = true, .as.err = ars_str_temp(_ars_err_%d) };\n",
                            rkey, id);
                } else if (rv->resolved_type && rv->resolved_type->can_fail) {
                    emit_indent(g);
                    fprintf(out, "ars_res_%s _ars_ret_%d = ", rkey, id);
                    emit_expr(g, rv);
                    fputs(";\n", out);
                    /* The string in the result moves from this function to its caller. */
                    bool ok_is_str = returns_str(g->cur_fn);
                    emit_indent(g);
                    fprintf(out, "if (_ars_ret_%d.is_err) ars_str_retain(_ars_ret_%d.as.err);\n", id, id);
                    if (ok_is_str) {
                        emit_indent(g);
                        fprintf(out, "else ars_str_retain(_ars_ret_%d.as.ok);\n", id);
                    }
                    emit_cleanup_since(g, 1, NULL);
                    emit_release_temps(g, 0);
                    emit_indent(g);
                    fprintf(out, "if (_ars_ret_%d.is_err) ars_str_temp(_ars_ret_%d.as.err);\n", id, id);
                    if (ok_is_str) {
                        emit_indent(g);
                        fprintf(out, "else ars_str_temp(_ars_ret_%d.as.ok);\n", id);
                    }
                    emit_indent(g);
                    fprintf(out, "return _ars_ret_%d;\n", id);
                } else {
                    const ScopeItem *moved = NULL;
                    if (rv->kind == EXPR_IDENT && rv->resolved_type &&
                        rv->resolved_type->borrow == BORROW_NONE &&
                        (rv->resolved_type->kind == TY_LIST || rv->resolved_type->kind == TY_ARENA)) {
                        moved = find_local(g, rv->as.ident.name, rv->as.ident.len);
                    }
                    emit_indent(g);
                    emit_type_ok(out, g->cur_fn->ret_type);
                    fprintf(out, " _ars_ok_%d = ", id);
                    emit_move_expr(g, rv, rv->resolved_type);
                    fputs(";\n", out);
                    emit_cleanup_since(g, 1, moved);
                    if (makes_temps(rv) || g->handler_depth > 0) emit_release_temps(g, 0);
                    emit_indent(g);
                    fprintf(out, "return (ars_res_%s){ .is_err = false, .as.ok = %s(_ars_ok_%d) };\n",
                            rkey, returns_str(g->cur_fn) ? "ars_str_temp" : "", id);
                }
                break;
            }
            if (s->as.ret.value) {
                int id = ++g->tmp_id;
                const ScopeItem *moved = NULL;
                if (s->as.ret.value->kind == EXPR_IDENT &&
                    s->as.ret.value->resolved_type &&
                    s->as.ret.value->resolved_type->borrow == BORROW_NONE &&
                    (s->as.ret.value->resolved_type->kind == TY_LIST ||
                     s->as.ret.value->resolved_type->kind == TY_ARENA)) {
                    moved = find_local(g, s->as.ret.value->as.ident.name, s->as.ret.value->as.ident.len);
                }
                emit_indent(g);
                emit_type(out, s->as.ret.value->resolved_type);
                fprintf(out, " _ars_ret_%d = ", id);
                emit_move_expr(g, s->as.ret.value, s->as.ret.value->resolved_type);
                fputs(";\n", out);
                emit_cleanup_since(g, 1, moved);
                if (makes_temps(s->as.ret.value) || g->handler_depth > 0) emit_release_temps(g, 0);
                emit_indent(g);
                fprintf(out, "return %s(_ars_ret_%d);\n", returns_str(g->cur_fn) ? "ars_str_temp" : "", id);
            } else {
                emit_cleanup_since(g, 1, NULL);
                if (g->handler_depth > 0) emit_release_temps(g, 0);
                emit_indent(g);
                fputs("return;\n", out);
            }
            break;

        case STMT_IF:
            emit_indent(g);
            fputs("if (", out);
            emit_condition(g, s->as.if_stmt.cond);
            fputs(") {\n", out);
            g->indent++;
            emit_block(g, s->as.if_stmt.then_block);
            g->indent--;
            emit_indent(g);
            fputc('}', out);
            if (s->as.if_stmt.else_block) {
                fputs(" else {\n", out);
                g->indent++;
                emit_block(g, s->as.if_stmt.else_block);
                g->indent--;
                emit_indent(g);
                fputc('}', out);
            }
            fputc('\n', out);
            break;

        case STMT_WHILE:
            if (g->loop_count == g->loop_cap) {
                g->loop_cap = g->loop_cap ? g->loop_cap * 2 : 8;
                g->loop_depths = xrealloc(g->loop_depths, g->loop_cap * sizeof(int));
                g->loop_handlers = xrealloc(g->loop_handlers, g->loop_cap * sizeof(int));
            }
            g->loop_handlers[g->loop_count] = g->handler_depth;
            g->loop_depths[g->loop_count++] = g->depth + 1;
            emit_indent(g);
            fputs("while (", out);
            emit_condition(g, s->as.while_stmt.cond);
            fputs(") {\n", out);
            g->indent++;
            emit_block(g, s->as.while_stmt.body);
            g->indent--;
            emit_indent(g);
            fputs("}\n", out);
            g->loop_count--;
            break;

        case STMT_BREAK:
            if (g->loop_count > 0) {
                emit_loop_exit(g);
            }
            emit_indent(g);
            fputs("break;\n", out);
            break;

        case STMT_CONTINUE:
            if (g->loop_count > 0) {
                emit_loop_exit(g);
            }
            emit_indent(g);
            fputs("continue;\n", out);
            break;

        case STMT_DEFER:
            push_defer(g, s->as.defer_stmt.call);
            break;

        case STMT_SPAWN: {
            const Expr *call = s->as.spawn_stmt.call;
            const FnDecl *fn = find_fn(g->prog, call->as.call.callee->as.ident.name,
                                       call->as.call.callee->as.ident.len);
            int id = s->as.spawn_stmt.spawn_id;
            int tmp = ++g->tmp_id;
            emit_indent(g);
            fprintf(out, "ars_spawn_ctx_%d *_ars_sc_%d = (ars_spawn_ctx_%d *)ars_task_inputs(sizeof(ars_spawn_ctx_%d));\n",
                    id, tmp, id, id);
            for (size_t i = 0; i < fn->param_count; i++) {
                emit_indent(g);
                fprintf(out, "_ars_sc_%d->a%zu = ", tmp, i);
                emit_move_expr(g, call->as.call.args[i], fn->params[i].type);
                fputs(";\n", out);
            }
            emit_indent(g);
            fprintf(out, "ars_spawn(ars_spawn_tramp_%d, _ars_sc_%d);\n", id, tmp);
            if (makes_temps(call)) emit_release_temps(g, g->handler_depth);
            break;
        }

        case STMT_BLOCK:
            emit_indent(g);
            fputs("{\n", out);
            g->indent++;
            emit_block(g, s->as.block_stmt.block);
            g->indent--;
            emit_indent(g);
            fputs("}\n", out);
            break;
    }
}

static void emit_block(Codegen *g, const Block *b) {
    g->depth++;
    for (size_t i = 0; i < b->count; i++) {
        emit_stmt(g, b->stmts[i]);
    }
    pop_scope(g, true);
}

static void emit_fn_sig(FILE *out, const FnDecl *fn) {
    emit_type(out, fn->ret_type);
    fprintf(out, " ars_fn_%.*s(", (int)fn->name_len, fn->name);
    if (fn->param_count == 0) {
        fputs("void", out);
    } else {
        for (size_t i = 0; i < fn->param_count; i++) {
            if (i > 0) fputs(", ", out);
            emit_type(out, fn->params[i].type);
            fprintf(out, " ars_v_%.*s", (int)fn->params[i].name_len, fn->params[i].name);
        }
    }
    fputc(')', out);
}

static void collect_res_expr(Codegen *g, Expr *e);

static void collect_res_stmt(Codegen *g, Stmt *s);

static void collect_res_block(Codegen *g, Block *b) {
    if (!b) return;
    for (size_t i = 0; i < b->count; i++) collect_res_stmt(g, b->stmts[i]);
}

static void collect_res_expr(Codegen *g, Expr *e) {
    if (!e) return;
    if (e->resolved_type && e->resolved_type->can_fail) {
        ensure_res_type(g, e->resolved_type);
    }
    switch (e->kind) {
        case EXPR_UNARY: collect_res_expr(g, e->as.unary.operand); break;
        case EXPR_BINARY:
            collect_res_expr(g, e->as.binary.left);
            collect_res_expr(g, e->as.binary.right);
            break;
        case EXPR_FIELD: collect_res_expr(g, e->as.field.object); break;
        case EXPR_INDEX:
            collect_res_expr(g, e->as.index.object);
            collect_res_expr(g, e->as.index.index);
            break;
        case EXPR_CALL:
            collect_res_expr(g, e->as.call.callee);
            for (size_t i = 0; i < e->as.call.arg_count; i++) collect_res_expr(g, e->as.call.args[i]);
            break;
        case EXPR_STRUCT_LIT:
            for (size_t i = 0; i < e->as.struct_lit.init_count; i++) collect_res_expr(g, e->as.struct_lit.inits[i].value);
            break;
        default: break;
    }
}

static void collect_res_stmt(Codegen *g, Stmt *s) {
    if (!s) return;
    switch (s->kind) {
        case STMT_LET:
        case STMT_VAR:
            collect_res_expr(g, s->as.var_decl.init);
            collect_res_block(g, s->as.var_decl.err_block);
            break;
        case STMT_ASSIGN:
            collect_res_expr(g, s->as.assign.target);
            collect_res_expr(g, s->as.assign.value);
            break;
        case STMT_EXPR: collect_res_expr(g, s->as.expr.expr); break;
        case STMT_RETURN: collect_res_expr(g, s->as.ret.value); break;
        case STMT_IF:
            collect_res_expr(g, s->as.if_stmt.cond);
            collect_res_block(g, s->as.if_stmt.then_block);
            collect_res_block(g, s->as.if_stmt.else_block);
            break;
        case STMT_WHILE:
            collect_res_expr(g, s->as.while_stmt.cond);
            collect_res_block(g, s->as.while_stmt.body);
            break;
        case STMT_DEFER: collect_res_expr(g, s->as.defer_stmt.call); break;
        case STMT_SPAWN: collect_res_expr(g, s->as.spawn_stmt.call); break;
        case STMT_BLOCK: collect_res_block(g, s->as.block_stmt.block); break;
        case STMT_BREAK:
        case STMT_CONTINUE:
            break;
    }
}

static void emit_map_helpers(Codegen *g) {
    static const struct { const char *k; const char *ct; } keys[2] = {
        {"int", "ars_int"}, {"str", "ars_str"}
    };
    static const struct { const char *v; const char *ct; } prims[3] = {
        {"int", "ars_int"}, {"bool", "bool"}, {"str", "ars_str"}
    };
    for (int ki = 0; ki < 2; ki++) {
        for (int vi = 0; vi < 3; vi++) {
            fprintf(g->out,
                "static inline void ars_map_set_%s_%s(ArsMap *m, %s k, %s v) { ars_map_set_%s(m, k, &v); }\n"
                "static inline ars_res_%s ars_map_get_%s_%s(const ArsMap *m, %s k) { %s v = 0; if (!ars_map_get_%s(m, k, &v)) return (ars_res_%s){ .is_err = true, .as.err = ARS_LIT(\"key not found\") }; return (ars_res_%s){ .is_err = false, .as.ok = %s(v) }; }\n",
                keys[ki].k, prims[vi].v, keys[ki].ct, prims[vi].ct, keys[ki].k,
                prims[vi].v, keys[ki].k, prims[vi].v, keys[ki].ct, prims[vi].ct, keys[ki].k, prims[vi].v, prims[vi].v,
                vi == 2 ? "ars_str_keep" : "");
        }
        for (size_t si = 0; si < g->prog->struct_count; si++) {
            const StructDecl *sd = g->prog->structs[si];
            fprintf(g->out,
                "static inline void ars_map_set_%s_s_%.*s(ArsMap *m, %s k, ars_s_%.*s v) { ars_map_set_%s(m, k, &v); }\n"
                "static inline ars_res_s_%.*s ars_map_get_%s_s_%.*s(const ArsMap *m, %s k) { ars_s_%.*s v = {0}; if (!ars_map_get_%s(m, k, &v)) return (ars_res_s_%.*s){ .is_err = true, .as.err = ARS_LIT(\"key not found\") }; return (ars_res_s_%.*s){ .is_err = false, .as.ok = ars_copy_s_%.*s(v) }; }\n",
                keys[ki].k, (int)sd->name_len, sd->name, keys[ki].ct, (int)sd->name_len, sd->name, keys[ki].k,
                (int)sd->name_len, sd->name, keys[ki].k, (int)sd->name_len, sd->name, keys[ki].ct,
                (int)sd->name_len, sd->name, keys[ki].k,
                (int)sd->name_len, sd->name, (int)sd->name_len, sd->name, (int)sd->name_len, sd->name);
        }
    }
    fputc('\n', g->out);
}

bool emit_c11(const Program *prog, FILE *out) {
    Codegen g;
    memset(&g, 0, sizeof(g));
    g.prog = prog;
    g.out = out;

    fputs(
        "/* Generated by arsenal v0.1 */\n"
        "#include <stdbool.h>\n"
        "#include <stdint.h>\n"
        "#include <stdlib.h>\n"
        "#include \"arsenal_rt.h\"\n\n"
        "typedef ArsResStr ars_res_str;\n"
        "typedef ArsResFile ars_res_file;\n"
        "typedef ArsResSock ars_res_sock;\n\n",
        out
    );

    /* Forward struct declarations */
    for (size_t i = 0; i < prog->struct_count; i++) {
        const StructDecl *sd = prog->structs[i];
        fprintf(out, "typedef struct ars_s_%.*s ars_s_%.*s;\n",
                (int)sd->name_len, sd->name, (int)sd->name_len, sd->name);
    }
    if (prog->struct_count > 0) fputc('\n', out);

    /* Struct definitions */
    for (size_t i = 0; i < prog->struct_count; i++) {
        const StructDecl *sd = prog->structs[i];
        fprintf(out, "struct ars_s_%.*s {\n", (int)sd->name_len, sd->name);
        for (size_t f = 0; f < sd->field_count; f++) {
            fputs("    ", out);
            emit_type(out, sd->fields[f].type);
            fputc(' ', out);
            emit_field_name(out, sd->fields[f].name, sd->fields[f].name_len);
            fputs(";\n", out);
        }
        if (sd->field_count == 0) fputs("    char ars_empty; /* C structs need a field */\n", out);
        fputs("};\n\n", out);
    }

    emit_struct_helpers(&g);
    emit_empty_struct_helpers(&g);
    emit_pipe_helpers(&g);

    /* Collect gen pools needed across program (zero emitted if unused). */
    for (size_t i = 0; i < prog->fn_count; i++) {
        for (size_t p = 0; p < prog->fns[i]->param_count; p++) {
            if (prog->fns[i]->params[p].is_gen_slot) ensure_gen_pool(&g, prog->fns[i]->params[p].type);
        }
        collect_gen_pools_block(&g, prog->fns[i]->body);
    }
    for (size_t i = 0; i < g.gen_pool_count; i++) {
        fprintf(out, "static ArsGenPool _ars_gp_%d;\n", g.gen_pools[i].id);
    }
    if (g.gen_pool_count > 0) fputc('\n', out);

    /* Collect error union result types (from fn returns + map.get + builtins) */
    for (size_t i = 0; i < prog->fn_count; i++) {
        if (prog->fns[i]->ret_type->can_fail) {
            ensure_res_type(&g, prog->fns[i]->ret_type);
        }
        collect_res_block(&g, prog->fns[i]->body);
    }
    {
        TypeRef ti = { .kind = TY_INT, .can_fail = true };
        TypeRef tb = { .kind = TY_BOOL, .can_fail = true };
        ensure_res_type(&g, &ti);
        ensure_res_type(&g, &tb);
        for (size_t si = 0; si < prog->struct_count; si++) {
            TypeRef ts = { .kind = TY_STRUCT, .can_fail = true,
                           .name = prog->structs[si]->name,
                           .name_len = prog->structs[si]->name_len };
            ensure_res_type(&g, &ts);
        }
    }
    for (size_t i = 0; i < g.res_type_count; i++) {
        if (strcmp(g.res_types[i].key, "str") == 0 ||
            strcmp(g.res_types[i].key, "file") == 0 ||
            strcmp(g.res_types[i].key, "sock") == 0) {
            continue; /* typedef'd to ArsResStr / ArsResFile from arsenal_rt.h */
        }
        fprintf(out, "typedef struct ars_res_%s {\n"
                     "    bool is_err;\n"
                     "    union {\n"
                     "        ", g.res_types[i].key);
        emit_type_ok(out, &g.res_types[i].type);
        fputs(" ok;\n"
              "        ars_str err;\n"
              "    } as;\n"
              "} ars_res_", out);
        fprintf(out, "%s;\n\n", g.res_types[i].key);
    }

    emit_map_helpers(&g);

    /* Function forward declarations */
    for (size_t i = 0; i < prog->fn_count; i++) {
        emit_fn_sig(out, prog->fns[i]);
        fputs(";\n", out);
    }
    fputc('\n', out);

    /* Spawn trampoline structs and functions */
    for (size_t i = 0; i < prog->fn_count; i++) {
        emit_spawn_helpers_block(&g, prog->fns[i]->body);
    }

    /* Function definitions */
    bool has_main = false;
    for (size_t i = 0; i < prog->fn_count; i++) {
        const FnDecl *fn = prog->fns[i];
        g.cur_fn = fn;
        if (str_eq(fn->name, fn->name_len, "main", 4) && fn->param_count == 0) {
            has_main = true;
        }
        g.indent = 1;
        g.depth = 0;
        g.local_count = 0;
        g.defer_count = 0;
        g.uses_temps = false;
        g.handler_depth = 0;
        for (size_t p = 0; p < fn->param_count; p++) {
            const Param *pm = &fn->params[p];
            ScopeItem local = new_local(&g, pm->name, pm->name_len, pm->type);
            local.depth = 1;
            local.needs_cleanup = !pm->is_gen_slot && pm->type->kind != TY_PIPE &&
                                  (pm->type->kind != TY_STR || !borrows_strings(fn));
            push_local(&g, local);
        }
        char *body = NULL, *declarations = NULL;
        size_t body_len = 0, declarations_len = 0;
        g.out = open_memstream(&body, &body_len);
        g.declarations = open_memstream(&declarations, &declarations_len);
        if (!g.out || !g.declarations) {
            fprintf(stderr, "arsenal: out of memory\n");
            exit(1);
        }
        g.depth = 1;
        for (size_t p = 0; p < fn->param_count; p++) {
            const Param *param = &fn->params[p];
            if (!param->is_gen_slot) continue;
            const ScopeItem source = *find_local(&g, param->name, param->name_len);
            move_to_slot(&g, &source, param->type,
                         param->type->kind == TY_PIPE ||
                             (param->type->kind == TY_STR && borrows_strings(fn)));
        }
        g.depth = 0;
        emit_block(&g, fn->body);
        if (fclose(g.out) != 0 || fclose(g.declarations) != 0) {
            fprintf(stderr, "arsenal: out of memory\n");
            exit(1);
        }
        g.out = out;
        write_container_helpers(&g);
        emit_fn_sig(out, fn);
        fputs(" {\n", out);
        if (g.uses_temps) {
            fputs("    const size_t _ars_temps_0 = ars_temps_mark();\n", out);
        }
        fwrite(declarations, 1, declarations_len, out);
        fwrite(body, 1, body_len, out);
        free(declarations);
        free(body);
        fputs("}\n\n", out);
    }

    if (has_main) {
        fputs("int main(void) {\n", out);
        for (size_t i = 0; i < g.gen_pool_count; i++) {
            fprintf(out, "    _ars_gp_%d = ars_gen_pool_new(sizeof(", g.gen_pools[i].id);
            emit_type_base(out, g.gen_pools[i].type);
            fputs("), 0);\n", out);
        }
        fputs(
            "    ars_fn_main();\n"
            "    ars_runtime_join_all();\n"
            "    ars_runtime_cleanup();\n",
            out
        );
        for (size_t i = 0; i < g.gen_pool_count; i++) {
            fprintf(out, "    ars_gen_pool_free(&_ars_gp_%d);\n", g.gen_pools[i].id);
        }
        fputs("    return 0;\n}\n", out);
    }

    free(g.locals);
    free(g.defers);
    free(g.gen_pools);
    free(g.res_types);
    free(g.loop_depths);
    free(g.loop_handlers);
    free(g.hoists);
    free(g.used_pipes);
    return !ferror(out);
}
