#include "checker.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct VarEntry {
    const char *name;
    size_t len;
    TypeRef *type;      /* owned copy */
    bool is_mut;        /* var or write-borrowed param */
    bool is_moved;
    bool is_gen_slot;   /* local stored in an BeruGenPool slot */
    int move_line;      /* negative if a 'defer' gives it away when it runs */
    int move_number;    /* Checker.move_count at the last move */
    int scope_depth;
} VarEntry;

/* A variable that may hold a 'read'/'write' reference to another one. */
typedef struct Link {
    size_t variable;    /* positions in Checker.vars */
    size_t refers_to;
} Link;

/* What may have happened where several paths meet, such as after an 'if' or at
 * the start of the next round of a loop. */
typedef struct MoveState {
    int *move_lines;    /* one per variable, 0 = not moved */
    size_t count;
    Link *links;
    size_t link_count;
    bool reachable;     /* at least one path gets here */
} MoveState;

typedef struct LoopPaths {
    MoveState next_round;   /* 'continue' and the end of the body */
    MoveState after;        /* 'break' and a false condition */
    int scope_depth;        /* where the loop itself is */
} LoopPaths;

/* A loop that was already checked, so an outer loop need not repeat it. */
typedef struct CheckedLoop {
    const Stmt *loop;
    MoveState start;        /* every state a round was checked from */
    MoveState after;
    struct CheckedLoop *next;
} CheckedLoop;

typedef struct DeferredCall {
    Expr *call;
    int *own_moves;         /* move_line of each variable the call itself moves, 0 = it does not */
    size_t var_count;       /* variables declared before the 'defer' */
    int scope_depth;
} DeferredCall;

typedef struct Checker {
    Program *prog;
    CheckError *err;
    VarEntry *vars;
    size_t var_count;
    size_t var_cap;
    int scope_depth;
    int loop_depth;
    LoopPaths *loop;        /* innermost loop */
    CheckedLoop *checked_loops;
    Link *links;
    size_t link_count;
    size_t link_cap;
    DeferredCall *defers;
    size_t defer_count;
    size_t defer_cap;
    const DeferredCall *running_defer;  /* checking a deferred call where it runs */
    const Expr *plain_read;     /* struct variable read only for a field without references */
    bool in_next_round;     /* checking a loop body again after its own moves */
    bool path_ended;        /* after 'return', 'break', 'continue' or an endless loop */
    FnDecl *cur_fn;
    const char *file;   /* the file of the declaration being checked, in a folder build */
    const Expr *returned;   /* the value of the 'return' being checked */
    int next_spawn_id;
    int move_count;
} Checker;

static void *xcalloc(size_t n, size_t sz) {
    void *p = calloc(n, sz);
    if (!p) {
        fprintf(stderr, "beru: out of memory\n");
        exit(1);
    }
    return p;
}

static void *xrealloc(void *ptr, size_t sz) {
    void *p = realloc(ptr, sz);
    if (!p) {
        fprintf(stderr, "beru: out of memory\n");
        exit(1);
    }
    return p;
}

static void fail_at(Checker *c, int line, int col, const char *fmt, ...) {
    if (c->err->has_error) return;
    c->err->has_error = true;
    c->err->line = line;
    c->err->col = col;
    c->err->file = c->file;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(c->err->msg, sizeof(c->err->msg), fmt, ap);
    va_end(ap);
}

static bool str_eq(const char *a, size_t alen, const char *b, size_t blen) {
    return alen == blen && memcmp(a, b, alen) == 0;
}

static TypeRef *clone_type(const TypeRef *t) {
    if (!t) return NULL;
    TypeRef *copy = xcalloc(1, sizeof(TypeRef));
    copy->kind = t->kind;
    copy->borrow = t->borrow;
    copy->is_gen = t->is_gen;
    copy->can_fail = t->can_fail;
    copy->name = t->name;
    copy->name_len = t->name_len;
    copy->elem = clone_type(t->elem);
    copy->key = clone_type(t->key);
    return copy;
}

static TypeRef *make_simple_type(TypeKind k) {
    TypeRef *t = xcalloc(1, sizeof(TypeRef));
    t->kind = k;
    return t;
}

static void free_type_copy(TypeRef *t) {
    if (!t) return;
    free_type_copy(t->elem);
    free_type_copy(t->key);
    free(t);
}

static bool types_equal_base(const TypeRef *a, const TypeRef *b) {
    if (!a || !b) return false;
    if (a->kind != b->kind) return false;
    if (a->can_fail != b->can_fail) return false;
    if (a->kind == TY_STRUCT) {
        return str_eq(a->name, a->name_len, b->name, b->name_len);
    }
    if (a->kind == TY_PIPE || a->kind == TY_LIST) {
        return types_equal_base(a->elem, b->elem);
    }
    if (a->kind == TY_MAP) {
        return types_equal_base(a->key, b->key) && types_equal_base(a->elem, b->elem);
    }
    return true;
}

static bool is_move_type(const TypeRef *t) {
    if (!t) return false;
    if (t->borrow != BORROW_NONE) return false;
    return t->kind == TY_STRUCT || t->kind == TY_ARENA || t->kind == TY_LIST ||
           t->kind == TY_FILE || t->kind == TY_MAP || t->kind == TY_SOCK;
}

static StructDecl *find_struct(const Checker *c, const char *name, size_t len) {
    for (size_t i = 0; i < c->prog->struct_count; i++) {
        StructDecl *s = c->prog->structs[i];
        if (str_eq(s->name, s->name_len, name, len)) return s;
    }
    return NULL;
}

bool type_owns(const Program *prog, const TypeRef *type) {
    if (!type || type->borrow != BORROW_NONE) return false;
    if (type->kind != TY_STRUCT) return is_move_type(type) || type->kind == TY_PIPE;
    for (size_t i = 0; i < prog->struct_count; i++) {
        StructDecl *struct_decl = prog->structs[i];
        if (!str_eq(struct_decl->name, struct_decl->name_len, type->name, type->name_len)) continue;
        if (!struct_decl->owns_known) {
            for (size_t field_index = 0; field_index < struct_decl->field_count; field_index++) {
                if (type_owns(prog, struct_decl->fields[field_index].type)) struct_decl->owns = true;
            }
            struct_decl->owns_known = true;
        }
        return struct_decl->owns;
    }
    return false;
}

bool holds_strings(const Program *prog, const TypeRef *type) {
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

/* Moving a struct of plain numbers copies it, so the source keeps its value. */
static bool is_emptied_by_move(const Checker *c, const TypeRef *type) {
    return type_owns(c->prog, type) || (type->kind == TY_STRUCT && holds_strings(c->prog, type));
}

static bool is_builtin_function(const char *name, size_t len) {
    static const char *const names[] = {
        "say", "fail", "read_file", "write_file", "append_file", "file_exists",
        "remove_file", "open_file", "tcp_listen", "tcp_connect",
    };
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        if (str_eq(name, len, names[i], strlen(names[i]))) return true;
    }
    return false;
}

static FnDecl *find_fn(const Checker *c, const char *name, size_t len) {
    for (size_t i = 0; i < c->prog->fn_count; i++) {
        FnDecl *f = c->prog->fns[i];
        if (str_eq(f->name, f->name_len, name, len)) return f;
    }
    return NULL;
}

static Field *find_field(const StructDecl *sd, const char *name, size_t len) {
    for (size_t i = 0; i < sd->field_count; i++) {
        if (str_eq(sd->fields[i].name, sd->fields[i].name_len, name, len)) {
            return &sd->fields[i];
        }
    }
    return NULL;
}

static VarEntry *find_var(Checker *c, const char *name, size_t len) {
    size_t visible = c->running_defer ? c->running_defer->var_count : c->var_count;
    for (size_t i = visible; i > 0; i--) {
        VarEntry *v = &c->vars[i - 1];
        if (str_eq(v->name, v->len, name, len)) return v;
    }
    return NULL;
}

static void push_scope(Checker *c) {
    c->scope_depth++;
}

static void pop_scope(Checker *c) {
    while (c->var_count > 0 && c->vars[c->var_count - 1].scope_depth == c->scope_depth) {
        free_type_copy(c->vars[c->var_count - 1].type);
        c->var_count--;
    }
    size_t kept = 0;
    for (size_t i = 0; i < c->link_count; i++) {
        Link link = c->links[i];
        if (link.variable < c->var_count && link.refers_to < c->var_count) c->links[kept++] = link;
    }
    c->link_count = kept;
    c->scope_depth--;
}

static void declare_var(Checker *c, const char *name, size_t len, TypeRef *ty,
                        bool is_mut, int line, int col) {
    for (size_t i = c->var_count; i > 0; i--) {
        VarEntry *v = &c->vars[i - 1];
        if (v->scope_depth != c->scope_depth) break;
        if (str_eq(v->name, v->len, name, len)) {
            fail_at(c, line, col, "variable '%.*s' already declared in this scope",
                    (int)len, name);
            return;
        }
    }
    if (c->var_count == c->var_cap) {
        c->var_cap = c->var_cap ? c->var_cap * 2 : 16;
        c->vars = xrealloc(c->vars, c->var_cap * sizeof(VarEntry));
    }
    VarEntry *v = &c->vars[c->var_count++];
    v->name = name;
    v->len = len;
    v->type = clone_type(ty);
    v->is_mut = is_mut;
    v->is_moved = false;
    v->is_gen_slot = false;
    v->move_line = 0;
    v->move_number = 0;
    v->scope_depth = c->scope_depth;
}

static MoveState new_move_state(const Checker *c) {
    MoveState state = {0};
    state.count = c->var_count;
    state.move_lines = xcalloc(state.count + 1, sizeof(int));
    return state;
}

static void free_move_state(MoveState *state) {
    free(state->move_lines);
    free(state->links);
}

static MoveState current_state(const Checker *c) {
    MoveState state = new_move_state(c);
    state.reachable = !c->path_ended;
    for (size_t i = 0; i < state.count; i++) {
        if (c->vars[i].is_moved) state.move_lines[i] = c->vars[i].move_line;
    }
    state.link_count = c->link_count;
    state.links = xcalloc(state.link_count + 1, sizeof(Link));
    if (c->link_count) memcpy(state.links, c->links, c->link_count * sizeof(Link));
    return state;
}

static bool has_link(const Link *links, size_t count, Link link) {
    for (size_t i = 0; i < count; i++) {
        if (links[i].variable == link.variable && links[i].refers_to == link.refers_to) return true;
    }
    return false;
}

/* Adds one state to another: moved on any path counts as moved. Returns true
 * if that added anything. The latest line is kept, so a move after a refill is
 * not mistaken for the one before it. */
static bool merge_state(MoveState *into, const MoveState *from) {
    if (!from->reachable) return false;
    bool grew = !into->reachable;
    into->reachable = true;
    for (size_t i = 0; i < into->count; i++) {
        if (from->move_lines[i] == 0) continue;
        if (into->move_lines[i] != 0 && from->move_lines[i] <= into->move_lines[i]) continue;
        if (into->move_lines[i] <= 0) grew = true;
        into->move_lines[i] = from->move_lines[i];
    }
    if (from->link_count == 0) return grew;
    if (from->link_count == into->link_count &&
        memcmp(from->links, into->links, from->link_count * sizeof(Link)) == 0) {
        return grew;
    }
    into->links = xrealloc(into->links, (into->link_count + from->link_count) * sizeof(Link));
    size_t known = into->link_count;
    for (size_t i = 0; i < from->link_count; i++) {
        Link link = from->links[i];
        if (link.variable >= into->count || link.refers_to >= into->count) continue;
        if (has_link(into->links, known, link)) continue;
        into->links[into->link_count++] = link;
        grew = true;
    }
    return grew;
}

/* Adds the current path to a state. */
static void record_moves(const Checker *c, MoveState *state) {
    MoveState current = current_state(c);
    merge_state(state, &current);
    free_move_state(&current);
}

/* Continues checking from a recorded state. */
static void resume_from(Checker *c, const MoveState *state) {
    c->path_ended = !state->reachable;
    for (size_t i = 0; i < state->count; i++) {
        c->vars[i].is_moved = state->move_lines[i] != 0;
        c->vars[i].move_line = state->move_lines[i];
    }
    if (state->link_count > c->link_cap) {
        c->link_cap = state->link_count;
        c->links = xrealloc(c->links, c->link_cap * sizeof(Link));
    }
    if (state->link_count) memcpy(c->links, state->links, state->link_count * sizeof(Link));
    c->link_count = state->link_count;
}

static void fail_moved(Checker *c, const VarEntry *variable, int line, int col) {
    const char *message = "use of moved variable '%.*s' (moved at line %d)";
    if (c->running_defer) {
        message = "'%.*s' was moved at line %d, before this 'defer' runs";
    } else if (c->in_next_round) {
        message = "'%.*s' was moved at line %d in an earlier round of the loop";
    }
    fail_at(c, line, col, message, (int)variable->len, variable->name, abs(variable->move_line));
}

/* A deferred call may still read a moved struct that kept its value. */
static bool is_gone(const Checker *c, const VarEntry *variable) {
    return variable->is_moved &&
           (!c->running_defer || is_emptied_by_move(c, variable->type));
}

typedef bool (*TypeTest)(const TypeRef *t);

/* Whether the type, or anything inside it, passes the test. 'visited' has one
 * bool per struct and is made when the first struct is met. */
static bool type_contains_rec(const Checker *c, const TypeRef *t, TypeTest test, bool **visited) {
    if (!t) return false;
    if (test(t)) return true;
    if (t->kind == TY_LIST || t->kind == TY_PIPE) return type_contains_rec(c, t->elem, test, visited);
    if (t->kind == TY_MAP) {
        return type_contains_rec(c, t->key, test, visited) || type_contains_rec(c, t->elem, test, visited);
    }
    if (t->kind != TY_STRUCT) return false;
    const StructDecl *struct_decl = find_struct(c, t->name, t->name_len);
    if (!struct_decl) return false;
    size_t position = 0;
    while (c->prog->structs[position] != struct_decl) position++;
    if (!*visited) *visited = xcalloc(c->prog->struct_count, sizeof(bool));
    if ((*visited)[position]) return false;
    (*visited)[position] = true;
    for (size_t i = 0; i < struct_decl->field_count; i++) {
        if (type_contains_rec(c, struct_decl->fields[i].type, test, visited)) return true;
    }
    return false;
}

static bool type_contains(const Checker *c, const TypeRef *t, TypeTest test) {
    bool *visited = NULL;
    bool found = type_contains_rec(c, t, test, &visited);
    free(visited);
    return found;
}

static bool is_reference(const TypeRef *t) { return t->borrow != BORROW_NONE; }
static bool is_write_reference(const TypeRef *t) { return t->borrow == BORROW_MUT; }
static bool is_file_or_arena(const TypeRef *t) { return t->kind == TY_FILE || t->kind == TY_ARENA; }

static bool type_contains_borrow(const Checker *c, const TypeRef *t) {
    return type_contains(c, t, is_reference);
}

static bool type_contains_write(const Checker *c, const TypeRef *t) {
    return type_contains(c, t, is_write_reference);
}

/* These stay in the task that made them. */
static bool must_stay_in_task(const Checker *c, const TypeRef *t) {
    return type_contains(c, t, is_file_or_arena);
}

/* What references refer to. A set has one bool per variable. */

static bool *new_variable_set(const Checker *c) {
    return xcalloc(c->var_count + 1, sizeof(bool));
}

static void add_referents(const Checker *c, const VarEntry *variable, bool *set) {
    size_t position = (size_t)(variable - c->vars);
    for (size_t i = 0; i < c->link_count; i++) {
        if (c->links[i].variable == position) set[c->links[i].refers_to] = true;
    }
}

/* Adds everything the variables in the set lead to. */
static void follow_links(const Checker *c, bool *set) {
    bool changed = true;
    while (changed) {
        changed = false;
        for (size_t i = 0; i < c->link_count; i++) {
            if (set[c->links[i].variable] && !set[c->links[i].refers_to]) {
                set[c->links[i].refers_to] = true;
                changed = true;
            }
        }
    }
}

/* The variables that the references in a checked expression may refer to. */
static void add_sources(Checker *c, const Expr *e, bool *set) {
    if (!type_contains_borrow(c, e->resolved_type)) return;
    switch (e->kind) {
        case EXPR_IDENT:
            add_referents(c, find_var(c, e->as.ident.name, e->as.ident.len), set);
            break;
        case EXPR_BORROW: {
            const Expr *target = e->as.borrow.target;
            const VarEntry *variable = find_var(c, target->as.ident.name, target->as.ident.len);
            if (variable->type->borrow != BORROW_NONE) add_referents(c, variable, set);
            else set[variable - c->vars] = true;
            break;
        }
        case EXPR_STRUCT_LIT:
            for (size_t i = 0; i < e->as.struct_lit.init_count; i++) {
                add_sources(c, e->as.struct_lit.inits[i].value, set);
            }
            break;
        case EXPR_FIELD:
        case EXPR_INDEX: {
            const Expr *object = e->kind == EXPR_FIELD ? e->as.field.object : e->as.index.object;
            add_sources(c, object, set);
            if (object->resolved_type->borrow != BORROW_NONE) follow_links(c, set);
            break;
        }
        case EXPR_CALL:
            /* The result may refer to anything that was lent to the call. */
            if (e->as.call.is_method) add_sources(c, e->as.call.receiver, set);
            for (size_t i = 0; i < e->as.call.arg_count; i++) {
                add_sources(c, e->as.call.args[i], set);
            }
            follow_links(c, set);
            break;
        default:
            break;
    }
}

/* The variables that change when something is stored through an expression. */
static void add_places(Checker *c, const Expr *e, bool *set) {
    if (e->kind == EXPR_BORROW) e = e->as.borrow.target;
    if (e->kind == EXPR_IDENT) {
        const VarEntry *variable = find_var(c, e->as.ident.name, e->as.ident.len);
        set[variable - c->vars] = true;
        if (variable->type->borrow != BORROW_NONE) add_referents(c, variable, set);
        return;
    }
    if (e->kind == EXPR_FIELD) add_places(c, e->as.field.object, set);
    if (e->kind == EXPR_INDEX) add_places(c, e->as.index.object, set);
    add_sources(c, e, set);
}

static void add_link(Checker *c, size_t variable, size_t refers_to) {
    Link link = { .variable = variable, .refers_to = refers_to };
    if (variable == refers_to || has_link(c->links, c->link_count, link)) return;
    if (c->link_count == c->link_cap) {
        c->link_cap = c->link_cap ? c->link_cap * 2 : 16;
        c->links = xrealloc(c->links, c->link_cap * sizeof(Link));
    }
    c->links[c->link_count++] = link;
}

static void link_all(Checker *c, const bool *places, const bool *sources) {
    for (size_t place = 0; place < c->var_count; place++) {
        if (!places[place] || !type_contains_borrow(c, c->vars[place].type)) continue;
        for (size_t source = 0; source < c->var_count; source++) {
            if (sources[source]) add_link(c, place, source);
        }
    }
}

/* Records that a value was stored through 'object'. */
static void link_stored_value(Checker *c, const Expr *object, const Expr *value) {
    if (!type_contains_borrow(c, value->resolved_type)) return;
    bool *places = new_variable_set(c);
    bool *sources = new_variable_set(c);
    add_places(c, object, places);
    add_sources(c, value, sources);
    link_all(c, places, sources);
    free(places);
    free(sources);
}

/* Fails if anything the set leads to was emptied by a move. 'holder' is the
 * variable with the reference, or NULL if the reference has no name. */
static bool check_not_emptied(Checker *c, const VarEntry *holder, bool *set, int line, int col) {
    follow_links(c, set);
    for (size_t i = 0; i < c->var_count; i++) {
        const VarEntry *source = &c->vars[i];
        if (!set[i] || !source->is_moved || !is_emptied_by_move(c, source->type)) continue;
        const char *when = c->running_defer ? ", before this 'defer' runs" : "";
        if (holder) {
            fail_at(c, line, col, "'%.*s' refers to '%.*s', which was moved at line %d%s",
                    (int)holder->len, holder->name, (int)source->len, source->name,
                    abs(source->move_line), when);
        } else {
            fail_at(c, line, col, "this refers to '%.*s', which was moved at line %d%s",
                    (int)source->len, source->name, abs(source->move_line), when);
        }
        return false;
    }
    return true;
}

static bool check_referents(Checker *c, const VarEntry *holder, int line, int col) {
    if (c->link_count == 0) return true;
    bool *set = new_variable_set(c);
    add_referents(c, holder, set);
    bool ok = check_not_emptied(c, holder, set, line, col);
    free(set);
    return ok;
}

/* Checks a place again after the value or arguments for it were evaluated,
 * because those may have moved it. */
static bool check_still_there(Checker *c, const Expr *e) {
    if (e->kind == EXPR_IDENT) {
        const VarEntry *variable = find_var(c, e->as.ident.name, e->as.ident.len);
        if (is_gone(c, variable)) {
            fail_moved(c, variable, e->line, e->col);
            return false;
        }
        return variable->type->borrow == BORROW_NONE ||
               check_referents(c, variable, e->line, e->col);
    }
    if (e->resolved_type->borrow != BORROW_NONE) {
        bool *set = new_variable_set(c);
        add_sources(c, e, set);
        bool ok = check_not_emptied(c, NULL, set, e->line, e->col);
        free(set);
        if (!ok) return false;
    }
    if (e->kind == EXPR_FIELD) return check_still_there(c, e->as.field.object);
    if (e->kind == EXPR_INDEX) return check_still_there(c, e->as.index.object);
    return true;
}

/* Method arguments run before the receiver. Fails if they gave away a variable
 * that the receiver still reads, such as in rows[row.len()].push(row). */
static bool check_unmoved_since(Checker *c, const Expr *e, int moves_before) {
    switch (e->kind) {
        case EXPR_BORROW: return check_unmoved_since(c, e->as.borrow.target, moves_before);
        case EXPR_IDENT: {
            const VarEntry *variable = find_var(c, e->as.ident.name, e->as.ident.len);
            if (is_gone(c, variable) && variable->move_number > moves_before) {
                fail_moved(c, variable, e->line, e->col);
                return false;
            }
            return c->move_count == moves_before || variable->type->borrow == BORROW_NONE ||
                   check_referents(c, variable, e->line, e->col);
        }
        case EXPR_UNARY: return check_unmoved_since(c, e->as.unary.operand, moves_before);
        case EXPR_BINARY:
            return check_unmoved_since(c, e->as.binary.left, moves_before) &&
                   check_unmoved_since(c, e->as.binary.right, moves_before);
        case EXPR_FIELD: return check_unmoved_since(c, e->as.field.object, moves_before);
        case EXPR_INDEX:
            return check_unmoved_since(c, e->as.index.object, moves_before) &&
                   check_unmoved_since(c, e->as.index.index, moves_before);
        case EXPR_CALL:
            if (e->as.call.is_method && !check_unmoved_since(c, e->as.call.receiver, moves_before)) return false;
            for (size_t i = 0; i < e->as.call.arg_count; i++) {
                if (!check_unmoved_since(c, e->as.call.args[i], moves_before)) return false;
            }
            return true;
        case EXPR_STRUCT_LIT:
            for (size_t i = 0; i < e->as.struct_lit.init_count; i++) {
                if (!check_unmoved_since(c, e->as.struct_lit.inits[i].value, moves_before)) return false;
            }
            return true;
        case EXPR_LIST_NEW: return !e->as.list_new.capacity || check_unmoved_since(c, e->as.list_new.capacity, moves_before);
        case EXPR_PIPE_NEW: return !e->as.pipe_new.capacity || check_unmoved_since(c, e->as.pipe_new.capacity, moves_before);
        case EXPR_INT:
        case EXPR_BOOL:
        case EXPR_STR:
        case EXPR_MAP_NEW:
        case EXPR_ARENA_NEW:
            return true;
    }
    return true;
}

/* After the arguments: a later one may have moved what an earlier one refers
 * to, and the call may store a reference through a 'write' one. */
static bool check_call_references(Checker *c, const Expr *call) {
    if (call->as.call.is_method) {
        if (call->as.call.arg_count == 0) return true;
        const Expr *receiver = call->as.call.receiver;
        if (!check_unmoved_since(c, receiver, call->as.call.moves_before)) return false;
        if (!check_still_there(c, receiver)) return false;
        const Expr *stored = call->as.call.args[call->as.call.arg_count - 1];
        link_stored_value(c, receiver, stored);
        return true;
    }
    bool has_reference = false;
    for (size_t i = 0; i < call->as.call.arg_count; i++) {
        if (type_contains_borrow(c, call->as.call.args[i]->resolved_type)) has_reference = true;
    }
    if (!has_reference) return true;

    bool *sources = new_variable_set(c);
    bool *places = new_variable_set(c);
    for (size_t i = 0; i < call->as.call.arg_count; i++) {
        const Expr *argument = call->as.call.args[i];
        add_sources(c, argument, sources);
        if (type_contains_write(c, argument->resolved_type)) add_places(c, argument, places);
    }
    bool ok = check_not_emptied(c, NULL, sources, call->line, call->col);
    if (ok) {
        follow_links(c, places);
        link_all(c, places, sources);
    }
    free(sources);
    free(places);
    return ok;
}

/* Whether a value of type t can hold a pipe whose element is 'elem'. */
static bool reaches_pipe_of(const Checker *c, const TypeRef *t, const TypeRef *elem, bool **visited) {
    if (!t) return false;
    if (t->kind == TY_PIPE && t->elem && types_equal_base(t->elem, elem)) return true;
    if (t->kind == TY_LIST || t->kind == TY_PIPE) return reaches_pipe_of(c, t->elem, elem, visited);
    if (t->kind == TY_MAP) {
        return reaches_pipe_of(c, t->key, elem, visited) || reaches_pipe_of(c, t->elem, elem, visited);
    }
    if (t->kind != TY_STRUCT) return false;
    const StructDecl *struct_decl = find_struct(c, t->name, t->name_len);
    if (!struct_decl) return false;
    size_t position = 0;
    while (c->prog->structs[position] != struct_decl) position++;
    if (!*visited) *visited = xcalloc(c->prog->struct_count, sizeof(bool));
    if ((*visited)[position]) return false;
    (*visited)[position] = true;
    for (size_t i = 0; i < struct_decl->field_count; i++) {
        if (reaches_pipe_of(c, struct_decl->fields[i].type, elem, visited)) return true;
    }
    return false;
}

static bool validate_pipe_element(Checker *c, const TypeRef *elem, int line, int col) {
    /* A pipe counts its users. One that holds itself, directly or through other
     * pipes, keeps its own count above zero and is never freed. */
    bool *visited = NULL;
    bool holds_itself = reaches_pipe_of(c, elem, elem, &visited);
    free(visited);
    if (holds_itself) {
        fail_at(c, line, col, "a pipe cannot carry a value that can hold the same kind of pipe: it would never be freed");
        return false;
    }
    if (type_contains_borrow(c, elem)) {
        fail_at(c, line, col, "pipe element type cannot contain a 'read'/'write' reference");
        return false;
    }
    if (must_stay_in_task(c, elem)) {
        fail_at(c, line, col, "a pipe cannot carry 'file' or 'arena'");
        return false;
    }
    return true;
}

static bool validate_type_ref(Checker *c, const TypeRef *t, bool allow_borrow,
                              int line, int col) {
    if (!t) return false;
    if (t->kind == TY_VOID) {
        fail_at(c, line, col, "'void' is only for a function that returns nothing");
        return false;
    }
    if (!allow_borrow && t->borrow != BORROW_NONE) {
        fail_at(c, line, col, "borrow types ('read'/'write') cannot be stored here");
        return false;
    }
    if (t->kind == TY_STRUCT && !find_struct(c, t->name, t->name_len)) {
        fail_at(c, line, col, "unknown struct type '%.*s'", (int)t->name_len, t->name);
        return false;
    }
    if (t->kind == TY_MAP) {
        if (!t->key || t->key->borrow != BORROW_NONE ||
            (t->key->kind != TY_INT && t->key->kind != TY_STR)) {
            fail_at(c, line, col, "map key type must be 'int' or 'str'");
            return false;
        }
        if (!t->elem || t->elem->borrow != BORROW_NONE ||
            (t->elem->kind != TY_INT && t->elem->kind != TY_BOOL &&
             t->elem->kind != TY_STR && t->elem->kind != TY_STRUCT)) {
            fail_at(c, line, col, "map value type must be 'int', 'bool', 'str', or a struct");
            return false;
        }
        return validate_type_ref(c, t->elem, false, line, col);
    }
    if (t->kind == TY_PIPE || t->kind == TY_LIST) {
        if (!t->elem || t->elem->borrow != BORROW_NONE) {
            fail_at(c, line, col, "element type cannot be a borrow");
            return false;
        }
        if (!validate_type_ref(c, t->elem, false, line, col)) {
            return false;
        }
        return t->kind != TY_PIPE || validate_pipe_element(c, t->elem, line, col);
    }
    return true;
}

static TypeRef *set_resolved(Expr *e, TypeRef *ty) {
    free_type_copy(e->resolved_type);
    e->resolved_type = ty;
    return ty;
}

static TypeRef *check_expr(Checker *c, Expr *e, bool consume_move);

static bool check_call_aliasing(Checker *c, Expr **args, size_t arg_count) {
    /* Track each identifier borrowed/moved in this single call's arguments. */
    struct Usage {
        const char *name;
        size_t len;
        int views;
        int muts;
        int moves;
    };
    if (arg_count <= 1) return true;
    struct Usage *used = xcalloc(arg_count, sizeof(struct Usage));
    size_t ucount = 0;

    bool ok = true;
    for (size_t i = 0; i < arg_count; i++) {
        Expr *a = args[i];
        const char *name = NULL;
        size_t len = 0;
        int is_view = 0, is_mut = 0, is_move = 0;

        if (a->kind == EXPR_BORROW && a->as.borrow.target &&
            a->as.borrow.target->kind == EXPR_IDENT) {
            name = a->as.borrow.target->as.ident.name;
            len = a->as.borrow.target->as.ident.len;
            if (a->as.borrow.kind == BORROW_VIEW) is_view = 1;
            else is_mut = 1;
        } else if (a->kind == EXPR_IDENT) {
            VarEntry *v = find_var(c, a->as.ident.name, a->as.ident.len);
            if (v && is_move_type(v->type)) {
                name = a->as.ident.name;
                len = a->as.ident.len;
                is_move = 1;
            }
        }

        if (!name) continue;

        size_t idx = ucount;
        for (size_t j = 0; j < ucount; j++) {
            if (str_eq(used[j].name, used[j].len, name, len)) {
                idx = j;
                break;
            }
        }
        if (idx == ucount) {
            used[ucount].name = name;
            used[ucount].len = len;
            ucount++;
        }
        used[idx].views += is_view;
        used[idx].muts += is_mut;
        used[idx].moves += is_move;

        if (used[idx].muts > 1) {
            fail_at(c, a->line, a->col,
                    "cannot take two 'write' borrows of '%.*s' in the same call",
                    (int)len, name);
            ok = false;
            break;
        }
        if (used[idx].muts > 0 && used[idx].views > 0) {
            fail_at(c, a->line, a->col,
                    "cannot borrow '%.*s' as both 'write' and 'read' in the same call",
                    (int)len, name);
            ok = false;
            break;
        }
        if (used[idx].moves > 0 && (used[idx].views > 0 || used[idx].muts > 0 || used[idx].moves > 1)) {
            fail_at(c, a->line, a->col,
                    "cannot use or borrow '%.*s' after moving it in the same call",
                    (int)len, name);
            ok = false;
            break;
        }
    }

    free(used);
    return ok;
}

/* Is this a field without references, read from a struct variable? Then it does
 * not matter what the other fields refer to. */
static bool reads_plain_field(Checker *c, const Expr *e) {
    const Expr *object = e->as.field.object;
    if (object->kind != EXPR_IDENT) return false;
    const VarEntry *variable = find_var(c, object->as.ident.name, object->as.ident.len);
    if (!variable || variable->type->kind != TY_STRUCT || variable->type->borrow != BORROW_NONE) return false;
    const StructDecl *struct_decl = find_struct(c, variable->type->name, variable->type->name_len);
    const Field *field = struct_decl ? find_field(struct_decl, e->as.field.name, e->as.field.len) : NULL;
    return field && !type_contains_borrow(c, field->type);
}

static TypeRef *check_expr_kind(Checker *c, Expr *e, bool consume_move);

/* For the few places that deal with an error themselves. */
static TypeRef *check_fallible_expr(Checker *c, Expr *e, bool consume_move) {
    TypeRef *type = check_expr_kind(c, e, consume_move);
    if (type && e->kind == EXPR_CALL && !check_call_references(c, e)) return NULL;
    return type;
}

/* Everywhere else a value that may be an error cannot be used. */
static TypeRef *check_expr(Checker *c, Expr *e, bool consume_move) {
    TypeRef *type = check_fallible_expr(c, e, consume_move);
    if (type && type->can_fail) {
        fail_at(c, e->line, e->col, "fallible value must be handled with 'else' before use");
        return NULL;
    }
    return type;
}

/* The variable or 'read' reference that makes a value read-only, or NULL.
 * The nearest reference decides, so a 'write' reference stored in a read-only
 * struct can still be used to change what it refers to. */
static const Expr *read_only_source(Checker *c, const Expr *e) {
    if (e->resolved_type->borrow != BORROW_NONE) {
        return e->resolved_type->borrow == BORROW_VIEW ? e : NULL;
    }
    if (e->kind == EXPR_FIELD) return read_only_source(c, e->as.field.object);
    if (e->kind == EXPR_INDEX) return read_only_source(c, e->as.index.object);
    if (e->kind != EXPR_IDENT) return NULL;
    return find_var(c, e->as.ident.name, e->as.ident.len)->is_mut ? NULL : e;
}

/* Rejects changing a value that sits in, or was reached through, something read-only. */
static bool check_can_change_inside(Checker *c, const Expr *value, const Expr *at,
                                    const char *action, const char *kind) {
    const Expr *source = read_only_source(c, value);
    if (!source) return true;
    if (source->resolved_type->borrow == BORROW_VIEW) {
        fail_at(c, at->line, at->col, "cannot %s a %s reached through a 'read' reference", action, kind);
    } else {
        fail_at(c, at->line, at->col,
                "cannot %s a %s inside immutable 'let' variable '%.*s' (declare it with 'var')",
                action, kind, (int)source->as.ident.len, source->as.ident.name);
    }
    return false;
}

/* Rejects calling a method that changes a read-only list, map or file. */
static bool check_can_change(Checker *c, const Expr *callee, const char *kind) {
    const Expr *value = callee->as.field.object;
    int name_len = (int)callee->as.field.len;
    const char *name = callee->as.field.name;
    if (value->kind != EXPR_IDENT) {
        char action[32];
        snprintf(action, sizeof(action), "call '%.*s' on", name_len, name);
        return check_can_change_inside(c, value, callee, action, kind);
    }
    if (!read_only_source(c, value)) return true;
    if (value->resolved_type->borrow == BORROW_VIEW) {
        fail_at(c, callee->line, callee->col, "cannot call '%.*s' on read-only 'read' %s '%.*s'",
                name_len, name, kind, (int)value->as.ident.len, value->as.ident.name);
    } else {
        fail_at(c, callee->line, callee->col,
                "cannot call '%.*s' on immutable 'let' %s '%.*s' (declare it with 'var')",
                name_len, name, kind, (int)value->as.ident.len, value->as.ident.name);
    }
    return false;
}

static TypeRef *check_expr_kind(Checker *c, Expr *e, bool consume_move) {
    if (!e || c->err->has_error) return NULL;

    switch (e->kind) {
        case EXPR_INT:
            return set_resolved(e, make_simple_type(TY_INT));
        case EXPR_BOOL:
            return set_resolved(e, make_simple_type(TY_BOOL));
        case EXPR_STR:
            return set_resolved(e, make_simple_type(TY_STR));
        case EXPR_ARENA_NEW:
            return set_resolved(e, make_simple_type(TY_ARENA));

        case EXPR_PIPE_NEW: {
            if (!validate_type_ref(c, e->as.pipe_new.elem_type, false, e->line, e->col)) {
                return NULL;
            }
            if (!validate_pipe_element(c, e->as.pipe_new.elem_type, e->line, e->col)) return NULL;
            if (e->as.pipe_new.capacity) {
                TypeRef *ct = check_expr(c, e->as.pipe_new.capacity, false);
                if (!ct || ct->kind != TY_INT || ct->borrow != BORROW_NONE) {
                    fail_at(c, e->as.pipe_new.capacity->line, e->as.pipe_new.capacity->col,
                            "pipe capacity must be an 'int'");
                    return NULL;
                }
            }
            TypeRef *pt = make_simple_type(TY_PIPE);
            pt->elem = clone_type(e->as.pipe_new.elem_type);
            return set_resolved(e, pt);
        }

        case EXPR_MAP_NEW: {
            TypeRef *kt = e->as.map_new.key_type;
            TypeRef *vt = e->as.map_new.val_type;
            if (!kt || kt->borrow != BORROW_NONE || (kt->kind != TY_INT && kt->kind != TY_STR)) {
                fail_at(c, e->line, e->col, "map key type must be 'int' or 'str'");
                return NULL;
            }
            if (!vt || vt->borrow != BORROW_NONE ||
                (vt->kind != TY_INT && vt->kind != TY_BOOL &&
                 vt->kind != TY_STR && vt->kind != TY_STRUCT)) {
                fail_at(c, e->line, e->col, "map value type must be 'int', 'bool', 'str', or a struct");
                return NULL;
            }
            if (!validate_type_ref(c, vt, false, e->line, e->col)) {
                return NULL;
            }
            TypeRef *mt = make_simple_type(TY_MAP);
            mt->key = clone_type(kt);
            mt->elem = clone_type(vt);
            return set_resolved(e, mt);
        }

        case EXPR_LIST_NEW: {
            if (!validate_type_ref(c, e->as.list_new.elem_type, false, e->line, e->col)) {
                return NULL;
            }
            if (e->as.list_new.capacity) {
                TypeRef *ct = check_expr(c, e->as.list_new.capacity, false);
                if (!ct || ct->kind != TY_INT || ct->borrow != BORROW_NONE) {
                    fail_at(c, e->as.list_new.capacity->line, e->as.list_new.capacity->col,
                            "list capacity must be an 'int'");
                    return NULL;
                }
            }
            TypeRef *lt = make_simple_type(TY_LIST);
            lt->elem = clone_type(e->as.list_new.elem_type);
            return set_resolved(e, lt);
        }

        case EXPR_INDEX: {
            TypeRef *ot = check_expr(c, e->as.index.object, false);
            if (!ot) return NULL;
            if (ot->kind != TY_LIST) {
                fail_at(c, e->line, e->col, "indexing requires a '[]T' list");
                return NULL;
            }
            TypeRef *it = check_expr(c, e->as.index.index, false);
            if (!it || it->kind != TY_INT || it->borrow != BORROW_NONE) {
                fail_at(c, e->as.index.index->line, e->as.index.index->col,
                        "list index must be an 'int'");
                return NULL;
            }
            if (!check_still_there(c, e->as.index.object)) return NULL;
            if (consume_move && ot->elem->kind != TY_PIPE && type_owns(c->prog, ot->elem)) {
                fail_at(c, e->line, e->col,
                        "cannot move an element that owns memory out of a list; use it in place");
                return NULL;
            }
            return set_resolved(e, clone_type(ot->elem));
        }

        case EXPR_IDENT: {
            VarEntry *v = find_var(c, e->as.ident.name, e->as.ident.len);
            if (!v) {
                fail_at(c, e->line, e->col, "undefined variable '%.*s'",
                        (int)e->as.ident.len, e->as.ident.name);
                return NULL;
            }
            if (is_gone(c, v)) {
                fail_moved(c, v, e->line, e->col);
                return NULL;
            }
            if (e != c->plain_read && !check_referents(c, v, e->line, e->col)) return NULL;
            TypeRef *res = clone_type(v->type);
            if (consume_move && is_move_type(v->type)) {
                v->is_moved = true;
                v->move_line = e->line;
                v->move_number = ++c->move_count;
            }
            e->as.ident.is_gen_slot = v->is_gen_slot;
            return set_resolved(e, res);
        }

        case EXPR_BORROW: {
            Expr *target = e->as.borrow.target;
            if (!target || target->kind != EXPR_IDENT) {
                fail_at(c, e->line, e->col, "can only borrow a variable directly");
                return NULL;
            }
            VarEntry *v = find_var(c, target->as.ident.name, target->as.ident.len);
            if (!v) {
                fail_at(c, target->line, target->col, "undefined variable '%.*s'",
                        (int)target->as.ident.len, target->as.ident.name);
                return NULL;
            }
            if (is_gone(c, v)) {
                fail_moved(c, v, e->line, e->col);
                return NULL;
            }
            if (!check_referents(c, v, e->line, e->col)) return NULL;
            if (e->as.borrow.kind == BORROW_MUT) {
                if (v->type->borrow == BORROW_VIEW) {
                    fail_at(c, e->line, e->col,
                            "cannot take 'write' borrow of read-only 'read' parameter '%.*s'",
                            (int)v->len, v->name);
                    return NULL;
                }
                if (v->type->borrow == BORROW_NONE && !v->is_mut) {
                    fail_at(c, e->line, e->col,
                            "cannot take 'write' borrow of immutable 'let' variable '%.*s' (declare it with 'var')",
                            (int)v->len, v->name);
                    return NULL;
                }
            }
            TypeRef *bt = clone_type(v->type);
            bt->borrow = e->as.borrow.kind;
            bt->is_gen = e->as.borrow.emit_gen_ref;
            e->as.borrow.target_is_gen_slot = v->is_gen_slot;
            e->as.borrow.target_is_gen_param = (v->type->borrow != BORROW_NONE && v->type->is_gen);
            if (e->as.borrow.target_is_gen_param) {
                bt->is_gen = true;
                e->as.borrow.emit_gen_ref = true;
            }
            free_type_copy(target->resolved_type);
            target->resolved_type = clone_type(v->type);
            target->as.ident.is_gen_slot = v->is_gen_slot;
            return set_resolved(e, bt);
        }

        case EXPR_UNARY: {
            TypeRef *op = check_expr(c, e->as.unary.operand, false);
            if (!op) return NULL;
            if (e->as.unary.op == UN_TEXT) {
                if (op->kind != TY_INT && op->kind != TY_BOOL && op->kind != TY_STR) {
                    fail_at(c, e->line, e->col, "only 'int', 'bool' and 'str' can go inside text");
                    return NULL;
                }
                return set_resolved(e, make_simple_type(TY_STR));
            }
            if (e->as.unary.op == UN_NEG) {
                if (op->kind != TY_INT || op->borrow != BORROW_NONE) {
                    fail_at(c, e->line, e->col, "unary '-' requires an 'int'");
                    return NULL;
                }
                return set_resolved(e, make_simple_type(TY_INT));
            }
            if (op->kind != TY_BOOL || op->borrow != BORROW_NONE) {
                fail_at(c, e->line, e->col, "unary '!' requires a 'bool'");
                return NULL;
            }
            return set_resolved(e, make_simple_type(TY_BOOL));
        }

        case EXPR_BINARY: {
            TypeRef *lt = check_expr(c, e->as.binary.left, false);
            TypeRef *rt = check_expr(c, e->as.binary.right, false);
            if (!lt || !rt) return NULL;
            switch (e->as.binary.op) {
                case BIN_ADD:
                    if (lt->kind == TY_STR && rt->kind == TY_STR &&
                        lt->borrow == BORROW_NONE && rt->borrow == BORROW_NONE) {
                        return set_resolved(e, make_simple_type(TY_STR));
                    }
                    if (lt->kind != TY_INT || rt->kind != TY_INT ||
                        lt->borrow != BORROW_NONE || rt->borrow != BORROW_NONE) {
                        fail_at(c, e->line, e->col, "'+' requires two 'int' or two 'str' operands");
                        return NULL;
                    }
                    return set_resolved(e, make_simple_type(TY_INT));
                case BIN_SUB:
                case BIN_MUL:
                case BIN_DIV:
                case BIN_MOD:
                    if (lt->kind != TY_INT || rt->kind != TY_INT ||
                        lt->borrow != BORROW_NONE || rt->borrow != BORROW_NONE) {
                        fail_at(c, e->line, e->col, "arithmetic operators require 'int' operands");
                        return NULL;
                    }
                    return set_resolved(e, make_simple_type(TY_INT));
                case BIN_LT:
                case BIN_LE:
                case BIN_GT:
                case BIN_GE:
                    if (lt->kind != TY_INT || rt->kind != TY_INT ||
                        lt->borrow != BORROW_NONE || rt->borrow != BORROW_NONE) {
                        fail_at(c, e->line, e->col, "comparison operators require 'int' operands");
                        return NULL;
                    }
                    return set_resolved(e, make_simple_type(TY_BOOL));
                case BIN_EQ:
                case BIN_NE:
                    if (lt->kind == TY_VOID || rt->kind == TY_VOID) {
                        fail_at(c, e->line, e->col,
                                "cannot compare the result of a function that returns nothing");
                        return NULL;
                    }
                    if (!types_equal_base(lt, rt) || lt->kind == TY_STRUCT ||
                        lt->kind == TY_ARENA) {
                        fail_at(c, e->line, e->col, "incompatible operands for equality check");
                        return NULL;
                    }
                    if (lt->kind == TY_LIST || lt->kind == TY_MAP ||
                        lt->kind == TY_FILE || lt->kind == TY_SOCK) {
                        fail_at(c, e->line, e->col,
                                "'==' and '!=' cannot compare lists, maps, files or sockets");
                        return NULL;
                    }
                    return set_resolved(e, make_simple_type(TY_BOOL));
                case BIN_AND:
                case BIN_OR:
                    if (lt->kind != TY_BOOL || rt->kind != TY_BOOL ||
                        lt->borrow != BORROW_NONE || rt->borrow != BORROW_NONE) {
                        fail_at(c, e->line, e->col, "logical operators require 'bool' operands");
                        return NULL;
                    }
                    return set_resolved(e, make_simple_type(TY_BOOL));
            }
            return NULL;
        }

        case EXPR_FIELD: {
            if (reads_plain_field(c, e)) c->plain_read = e->as.field.object;
            TypeRef *ot = check_expr(c, e->as.field.object, false);
            if (!ot) return NULL;
            if (ot->kind != TY_STRUCT) {
                fail_at(c, e->line, e->col, "field access requires a struct");
                return NULL;
            }
            StructDecl *sd = find_struct(c, ot->name, ot->name_len);
            if (!sd) {
                fail_at(c, e->line, e->col, "unknown struct '%.*s'", (int)ot->name_len, ot->name);
                return NULL;
            }
            Field *f = find_field(sd, e->as.field.name, e->as.field.len);
            if (!f) {
                fail_at(c, e->line, e->col, "struct '%.*s' has no field '%.*s'",
                        (int)sd->name_len, sd->name, (int)e->as.field.len, e->as.field.name);
                return NULL;
            }
            /* Pipes are shared, so codegen retains them instead. */
            if (consume_move && f->type->kind != TY_PIPE && type_owns(c->prog, f->type)) {
                fail_at(c, e->line, e->col,
                        "cannot move '%.*s' out of a struct; use it in place or borrow the whole struct",
                        (int)f->name_len, f->name);
                return NULL;
            }
            return set_resolved(e, clone_type(f->type));
        }

        case EXPR_STRUCT_LIT: {
            StructDecl *sd = find_struct(c, e->as.struct_lit.name, e->as.struct_lit.name_len);
            if (!sd) {
                fail_at(c, e->line, e->col, "unknown struct '%.*s'",
                        (int)e->as.struct_lit.name_len, e->as.struct_lit.name);
                return NULL;
            }
            if (e->as.struct_lit.init_count != sd->field_count) {
                fail_at(c, e->line, e->col, "struct '%.*s' expects %zu fields, got %zu",
                        (int)sd->name_len, sd->name, sd->field_count,
                        e->as.struct_lit.init_count);
                return NULL;
            }
            for (size_t i = 0; i < e->as.struct_lit.init_count; i++) {
                FieldInit *fi = &e->as.struct_lit.inits[i];
                Field *f = find_field(sd, fi->name, fi->name_len);
                if (!f) {
                    fail_at(c, fi->line, fi->col, "struct '%.*s' has no field '%.*s'",
                            (int)sd->name_len, sd->name, (int)fi->name_len, fi->name);
                    return NULL;
                }
                /* Naming one field twice would leave another one without a value. */
                for (size_t earlier = 0; earlier < i; earlier++) {
                    const FieldInit *other = &e->as.struct_lit.inits[earlier];
                    if (!str_eq(other->name, other->name_len, fi->name, fi->name_len)) continue;
                    fail_at(c, fi->line, fi->col, "field '%.*s' is given twice",
                            (int)fi->name_len, fi->name);
                    return NULL;
                }
                TypeRef *vt = check_expr(c, fi->value, true);
                if (!vt) return NULL;
                if (!types_equal_base(vt, f->type) || vt->borrow != f->type->borrow) {
                    fail_at(c, fi->line, fi->col,
                            "type mismatch initializing field '%.*s'",
                            (int)fi->name_len, fi->name);
                    return NULL;
                }
                if (f->type->borrow != BORROW_NONE) {
                    vt->is_gen = true;
                    if (fi->value->kind == EXPR_BORROW) {
                        fi->value->as.borrow.emit_gen_ref = true;
                    }
                }
            }
            TypeRef *st = make_simple_type(TY_STRUCT);
            st->name = sd->name;
            st->name_len = sd->name_len;
            return set_resolved(e, st);
        }

        case EXPR_CALL: {
            Expr *callee = e->as.call.callee;

            /* Builtin fail(msg) for error union T! functions */
            if (callee->kind == EXPR_IDENT &&
                str_eq(callee->as.ident.name, callee->as.ident.len, "fail", 4)) {
                if (!c->cur_fn->ret_type->can_fail) {
                    fail_at(c, e->line, e->col,
                            "'fail' can only be used in a function returning 'T!'");
                    return NULL;
                }
                if (e != c->returned) {
                    fail_at(c, e->line, e->col, "'fail' can only be used as 'return fail(...)'");
                    return NULL;
                }
                if (e->as.call.arg_count != 1) {
                    fail_at(c, e->line, e->col, "'fail' expects 1 'str' argument");
                    return NULL;
                }
                TypeRef *at = check_expr(c, e->as.call.args[0], false);
                if (!at || at->kind != TY_STR || at->borrow != BORROW_NONE) {
                    fail_at(c, e->as.call.args[0]->line, e->as.call.args[0]->col,
                            "'fail' expects a 'str' error message");
                    return NULL;
                }
                return set_resolved(e, clone_type(c->cur_fn->ret_type));
            }

            /* Builtin say(x) */
            if (callee->kind == EXPR_IDENT &&
                str_eq(callee->as.ident.name, callee->as.ident.len, "say", 3)) {
                if (e->as.call.arg_count != 1) {
                    fail_at(c, e->line, e->col, "'say' expects 1 argument");
                    return NULL;
                }
                TypeRef *at = check_fallible_expr(c, e->as.call.args[0], false);
                if (!at) return NULL;
                if (at->can_fail) {
                    fail_at(c, e->line, e->col, "fallible value must be handled with 'else' before printing");
                    return NULL;
                }
                if (at->kind != TY_INT && at->kind != TY_BOOL && at->kind != TY_STR) {
                    fail_at(c, e->line, e->col, "'say' supports int, bool, or str");
                    return NULL;
                }
                return set_resolved(e, make_simple_type(TY_VOID));
            }

            /* File I/O builtins */
            if (callee->kind == EXPR_IDENT) {
                const char *nm = callee->as.ident.name;
                size_t nl = callee->as.ident.len;
                bool is_read = str_eq(nm, nl, "read_file", 9);
                bool is_exists = str_eq(nm, nl, "file_exists", 11);
                bool is_remove = str_eq(nm, nl, "remove_file", 11);
                bool is_write = str_eq(nm, nl, "write_file", 10);
                bool is_append = str_eq(nm, nl, "append_file", 11);

                if (is_read || is_exists || is_remove) {
                    if (e->as.call.arg_count != 1) {
                        fail_at(c, e->line, e->col, "'%.*s' expects 1 argument", (int)nl, nm);
                        return NULL;
                    }
                    TypeRef *at = check_expr(c, e->as.call.args[0], false);
                    if (!at || at->kind != TY_STR || at->borrow != BORROW_NONE) {
                        fail_at(c, e->as.call.args[0]->line, e->as.call.args[0]->col,
                                "'%.*s' expects a 'str' path", (int)nl, nm);
                        return NULL;
                    }
                    return set_resolved(e, make_simple_type(is_read ? TY_STR : TY_BOOL));
                }
                if (str_eq(nm, nl, "tcp_listen", 10) || str_eq(nm, nl, "tcp_connect", 11)) {
                    if (e->as.call.arg_count != 2) {
                        fail_at(c, e->line, e->col, "'%.*s' expects 2 arguments (host, port)", (int)nl, nm);
                        return NULL;
                    }
                    TypeRef *p0 = check_expr(c, e->as.call.args[0], false);
                    TypeRef *p1 = check_expr(c, e->as.call.args[1], false);
                    if (!p0 || p0->kind != TY_STR || p0->borrow != BORROW_NONE || p0->can_fail ||
                        !p1 || p1->kind != TY_INT || p1->borrow != BORROW_NONE || p1->can_fail) {
                        fail_at(c, e->line, e->col, "'%.*s' expects (str, int)", (int)nl, nm);
                        return NULL;
                    }
                    TypeRef *st = make_simple_type(TY_SOCK);
                    st->can_fail = true;
                    return set_resolved(e, st);
                }
                if (str_eq(nm, nl, "open_file", 9)) {
                    if (e->as.call.arg_count != 2) {
                        fail_at(c, e->line, e->col, "'open_file' expects 2 arguments (path, mode)");
                        return NULL;
                    }
                    TypeRef *p0 = check_expr(c, e->as.call.args[0], false);
                    TypeRef *p1 = check_expr(c, e->as.call.args[1], false);
                    if (!p0 || p0->kind != TY_STR || p0->borrow != BORROW_NONE ||
                        !p1 || p1->kind != TY_STR || p1->borrow != BORROW_NONE) {
                        fail_at(c, e->line, e->col, "'open_file' expects (str, str)");
                        return NULL;
                    }
                    TypeRef *ft = make_simple_type(TY_FILE);
                    ft->can_fail = true;
                    return set_resolved(e, ft);
                }
                if (is_write || is_append) {
                    if (e->as.call.arg_count != 2) {
                        fail_at(c, e->line, e->col, "'%.*s' expects 2 arguments", (int)nl, nm);
                        return NULL;
                    }
                    TypeRef *p0 = check_expr(c, e->as.call.args[0], false);
                    TypeRef *p1 = check_expr(c, e->as.call.args[1], false);
                    if (!p0 || p0->kind != TY_STR || p0->borrow != BORROW_NONE ||
                        !p1 || p1->kind != TY_STR || p1->borrow != BORROW_NONE) {
                        fail_at(c, e->line, e->col,
                                "'%.*s' expects (str, str)", (int)nl, nm);
                        return NULL;
                    }
                    return set_resolved(e, make_simple_type(TY_BOOL));
                }
            }

            /* Method call: pipe.send / pipe.take / pipe.close, list.push / list.len */
            if (callee->kind == EXPR_FIELD) {
                TypeRef *rt = check_expr(c, callee->as.field.object, false);
                if (!rt) return NULL;
                e->as.call.is_method = true;
                e->as.call.moves_before = c->move_count;
                e->as.call.receiver = callee->as.field.object;
                e->as.call.method_name = callee->as.field.name;
                e->as.call.method_len = callee->as.field.len;

                if (rt->kind == TY_LIST) {
                    if (str_eq(callee->as.field.name, callee->as.field.len, "len", 3)) {
                        if (e->as.call.arg_count != 0) {
                            fail_at(c, e->line, e->col, "list.len expects 0 arguments");
                            return NULL;
                        }
                        return set_resolved(e, make_simple_type(TY_INT));
                    }
                    if (str_eq(callee->as.field.name, callee->as.field.len, "push", 4)) {
                        if (!check_can_change(c, callee, "list")) return NULL;
                        if (e->as.call.arg_count != 1) {
                            fail_at(c, e->line, e->col, "list.push expects 1 argument");
                            return NULL;
                        }
                        TypeRef *vt = check_expr(c, e->as.call.args[0], true);
                        if (!vt) return NULL;
                        if (!types_equal_base(vt, rt->elem) || vt->borrow != BORROW_NONE) {
                            fail_at(c, e->as.call.args[0]->line, e->as.call.args[0]->col,
                                    "list.push value type does not match element type");
                            return NULL;
                        }
                        return set_resolved(e, make_simple_type(TY_VOID));
                    }
                    fail_at(c, callee->line, callee->col, "unknown list method '%.*s'",
                            (int)callee->as.field.len, callee->as.field.name);
                    return NULL;
                }

                if (rt->kind == TY_STR) {
                    if (str_eq(callee->as.field.name, callee->as.field.len, "len", 3)) {
                        if (e->as.call.arg_count != 0) {
                            fail_at(c, e->line, e->col, "str.len expects 0 arguments");
                            return NULL;
                        }
                        return set_resolved(e, make_simple_type(TY_INT));
                    }
                    fail_at(c, callee->line, callee->col, "unknown str method '%.*s'",
                            (int)callee->as.field.len, callee->as.field.name);
                    return NULL;
                }

                if (rt->kind == TY_FILE) {
                    const char *mn = callee->as.field.name;
                    size_t ml = callee->as.field.len;
                    if (str_eq(mn, ml, "read_line", 9) || str_eq(mn, ml, "read_all", 8)) {
                        if (e->as.call.arg_count != 0) {
                            fail_at(c, e->line, e->col, "file.%.*s expects 0 arguments", (int)ml, mn);
                            return NULL;
                        }
                        TypeRef *st = make_simple_type(TY_STR);
                        st->can_fail = true;
                        return set_resolved(e, st);
                    }
                    if (str_eq(mn, ml, "write", 5)) {
                        if (!check_can_change(c, callee, "file")) return NULL;
                        if (e->as.call.arg_count != 1) {
                            fail_at(c, e->line, e->col, "file.write expects 1 'str' argument");
                            return NULL;
                        }
                        TypeRef *vt = check_expr(c, e->as.call.args[0], false);
                        if (!vt || vt->kind != TY_STR || vt->borrow != BORROW_NONE || vt->can_fail) {
                            fail_at(c, e->as.call.args[0]->line, e->as.call.args[0]->col,
                                    "file.write expects a 'str'");
                            return NULL;
                        }
                        return set_resolved(e, make_simple_type(TY_BOOL));
                    }
                    if (str_eq(mn, ml, "close", 5)) {
                        if (e->as.call.arg_count != 0) {
                            fail_at(c, e->line, e->col, "file.close expects 0 arguments");
                            return NULL;
                        }
                        return set_resolved(e, make_simple_type(TY_VOID));
                    }
                    fail_at(c, callee->line, callee->col, "unknown file method '%.*s'", (int)ml, mn);
                    return NULL;
                }

                if (rt->kind == TY_MAP) {
                    const char *mn = callee->as.field.name;
                    size_t ml = callee->as.field.len;
                    if (str_eq(mn, ml, "len", 3)) {
                        if (e->as.call.arg_count != 0) {
                            fail_at(c, e->line, e->col, "map.len expects 0 arguments");
                            return NULL;
                        }
                        return set_resolved(e, make_simple_type(TY_INT));
                    }
                    if (str_eq(mn, ml, "has", 3)) {
                        if (e->as.call.arg_count != 1) {
                            fail_at(c, e->line, e->col, "map.has expects 1 key argument");
                            return NULL;
                        }
                        TypeRef *kt = check_expr(c, e->as.call.args[0], false);
                        if (!kt || !types_equal_base(kt, rt->key) || kt->borrow != BORROW_NONE) {
                            fail_at(c, e->as.call.args[0]->line, e->as.call.args[0]->col,
                                    "map.has key type mismatch");
                            return NULL;
                        }
                        return set_resolved(e, make_simple_type(TY_BOOL));
                    }
                    if (str_eq(mn, ml, "get", 3)) {
                        if (e->as.call.arg_count != 1) {
                            fail_at(c, e->line, e->col, "map.get expects 1 key argument");
                            return NULL;
                        }
                        TypeRef *kt = check_expr(c, e->as.call.args[0], false);
                        if (!kt || !types_equal_base(kt, rt->key) || kt->borrow != BORROW_NONE) {
                            fail_at(c, e->as.call.args[0]->line, e->as.call.args[0]->col,
                                    "map.get key type mismatch");
                            return NULL;
                        }
                        if (type_owns(c->prog, rt->elem)) {
                            fail_at(c, e->line, e->col,
                                    "cannot 'get' a value that owns memory out of a map");
                            return NULL;
                        }
                        TypeRef *vt = clone_type(rt->elem);
                        vt->can_fail = true;
                        return set_resolved(e, vt);
                    }
                    if (str_eq(mn, ml, "set", 3) || str_eq(mn, ml, "del", 3)) {
                        if (!check_can_change(c, callee, "map")) return NULL;
                        if (str_eq(mn, ml, "del", 3)) {
                            if (e->as.call.arg_count != 1) {
                                fail_at(c, e->line, e->col, "map.del expects 1 key argument");
                                return NULL;
                            }
                            TypeRef *kt = check_expr(c, e->as.call.args[0], false);
                            if (!kt || !types_equal_base(kt, rt->key) || kt->borrow != BORROW_NONE) {
                                fail_at(c, e->as.call.args[0]->line, e->as.call.args[0]->col,
                                        "map.del key type mismatch");
                                return NULL;
                            }
                            return set_resolved(e, make_simple_type(TY_BOOL));
                        }
                        if (e->as.call.arg_count != 2) {
                            fail_at(c, e->line, e->col, "map.set expects 2 arguments (key, value)");
                            return NULL;
                        }
                        TypeRef *kt = check_expr(c, e->as.call.args[0], false);
                        TypeRef *vt = check_expr(c, e->as.call.args[1], true);
                        if (!kt || !types_equal_base(kt, rt->key) || kt->borrow != BORROW_NONE) {
                            fail_at(c, e->as.call.args[0]->line, e->as.call.args[0]->col,
                                    "map.set key type mismatch");
                            return NULL;
                        }
                        if (!vt || !types_equal_base(vt, rt->elem) || vt->borrow != BORROW_NONE) {
                            fail_at(c, e->as.call.args[1]->line, e->as.call.args[1]->col,
                                    "map.set value type mismatch");
                            return NULL;
                        }
                        return set_resolved(e, make_simple_type(TY_VOID));
                    }
                    fail_at(c, callee->line, callee->col, "unknown map method '%.*s'", (int)ml, mn);
                    return NULL;
                }

                if (rt->kind == TY_SOCK) {
                    const char *mn = callee->as.field.name;
                    size_t ml = callee->as.field.len;
                    if (str_eq(mn, ml, "accept", 6)) {
                        if (e->as.call.arg_count != 0) {
                            fail_at(c, e->line, e->col, "sock.accept expects 0 arguments");
                            return NULL;
                        }
                        TypeRef *st = make_simple_type(TY_SOCK);
                        st->can_fail = true;
                        return set_resolved(e, st);
                    }
                    if (str_eq(mn, ml, "read", 4)) {
                        if (e->as.call.arg_count != 1) {
                            fail_at(c, e->line, e->col, "sock.read expects 1 'int' argument");
                            return NULL;
                        }
                        TypeRef *mt = check_expr(c, e->as.call.args[0], false);
                        if (!mt || mt->kind != TY_INT || mt->borrow != BORROW_NONE || mt->can_fail) {
                            fail_at(c, e->as.call.args[0]->line, e->as.call.args[0]->col,
                                    "sock.read expects an 'int' max_bytes");
                            return NULL;
                        }
                        TypeRef *st = make_simple_type(TY_STR);
                        st->can_fail = true;
                        return set_resolved(e, st);
                    }
                    if (str_eq(mn, ml, "write", 5)) {
                        if (e->as.call.arg_count != 1) {
                            fail_at(c, e->line, e->col, "sock.write expects 1 'str' argument");
                            return NULL;
                        }
                        TypeRef *vt = check_expr(c, e->as.call.args[0], false);
                        if (!vt || vt->kind != TY_STR || vt->borrow != BORROW_NONE || vt->can_fail) {
                            fail_at(c, e->as.call.args[0]->line, e->as.call.args[0]->col,
                                    "sock.write expects a 'str'");
                            return NULL;
                        }
                        return set_resolved(e, make_simple_type(TY_BOOL));
                    }
                    if (str_eq(mn, ml, "close", 5)) {
                        if (e->as.call.arg_count != 0) {
                            fail_at(c, e->line, e->col, "sock.close expects 0 arguments");
                            return NULL;
                        }
                        return set_resolved(e, make_simple_type(TY_VOID));
                    }
                    fail_at(c, callee->line, callee->col, "unknown sock method '%.*s'", (int)ml, mn);
                    return NULL;
                }

                if (rt->kind != TY_PIPE) {
                    fail_at(c, callee->line, callee->col, "method calls are only supported on 'pipe', '[]T' lists, 'str', 'file', 'map', and 'sock'");
                    return NULL;
                }

                if (str_eq(callee->as.field.name, callee->as.field.len, "send", 4)) {
                    if (e->as.call.arg_count != 1) {
                        fail_at(c, e->line, e->col, "pipe.send expects 1 argument");
                        return NULL;
                    }
                    TypeRef *vt = check_expr(c, e->as.call.args[0], true);
                    if (!vt) return NULL;
                    if (!types_equal_base(vt, rt->elem) || vt->borrow != BORROW_NONE) {
                        fail_at(c, e->as.call.args[0]->line, e->as.call.args[0]->col,
                                "pipe.send value type does not match pipe element type");
                        return NULL;
                    }
                    return set_resolved(e, make_simple_type(TY_VOID));
                }
                if (str_eq(callee->as.field.name, callee->as.field.len, "take", 4)) {
                    if (e->as.call.arg_count != 0) {
                        fail_at(c, e->line, e->col, "pipe.take expects 0 arguments");
                        return NULL;
                    }
                    TypeRef *taken = clone_type(rt->elem);
                    taken->can_fail = true; /* the pipe may be closed and empty */
                    return set_resolved(e, taken);
                }
                if (str_eq(callee->as.field.name, callee->as.field.len, "close", 5)) {
                    if (e->as.call.arg_count != 0) {
                        fail_at(c, e->line, e->col, "pipe.close expects 0 arguments");
                        return NULL;
                    }
                    return set_resolved(e, make_simple_type(TY_VOID));
                }
                fail_at(c, callee->line, callee->col, "unknown pipe method '%.*s'",
                        (int)callee->as.field.len, callee->as.field.name);
                return NULL;
            }

            if (callee->kind != EXPR_IDENT) {
                fail_at(c, callee->line, callee->col, "invalid call target");
                return NULL;
            }

            FnDecl *fn = find_fn(c, callee->as.ident.name, callee->as.ident.len);
            if (!fn) {
                if (str_eq(callee->as.ident.name, callee->as.ident.len, "print", 5)) {
                    fail_at(c, callee->line, callee->col, "undefined function 'print'; use 'say'");
                    return NULL;
                }
                fail_at(c, callee->line, callee->col, "undefined function '%.*s'",
                        (int)callee->as.ident.len, callee->as.ident.name);
                return NULL;
            }
            if (e->as.call.arg_count != fn->param_count) {
                fail_at(c, e->line, e->col, "function '%.*s' expects %zu args, got %zu",
                        (int)fn->name_len, fn->name, fn->param_count, e->as.call.arg_count);
                return NULL;
            }

            /* Check borrow aliasing before mutating moved flags */
            if (!check_call_aliasing(c, e->as.call.args, e->as.call.arg_count)) {
                return NULL;
            }

            for (size_t i = 0; i < fn->param_count; i++) {
                Param *param = &fn->params[i];
                Expr *arg = e->as.call.args[i];
                bool consume = (param->type->borrow == BORROW_NONE);
                TypeRef *at = check_expr(c, arg, consume);
                if (!at) return NULL;
                if (!types_equal_base(at, param->type)) {
                    fail_at(c, arg->line, arg->col,
                            "argument %zu type mismatch calling '%.*s'",
                            i + 1, (int)fn->name_len, fn->name);
                    return NULL;
                }
                if (at->borrow != param->type->borrow) {
                    fail_at(c, arg->line, arg->col,
                            "argument %zu borrow mismatch calling '%.*s' (use 'read'/'write' explicitly)",
                            i + 1, (int)fn->name_len, fn->name);
                    return NULL;
                }
                if (param->is_gen && arg->kind == EXPR_BORROW) {
                    arg->as.borrow.emit_gen_ref = true;
                    at->is_gen = true;
                }
            }
            return set_resolved(e, clone_type(fn->ret_type));
        }
    }
    return NULL;
}

static bool block_always_returns(const Block *b) {
    if (!b || b->count == 0) return false;
    const Stmt *last = b->stmts[b->count - 1];
    if (last->kind == STMT_RETURN) return true;
    if (last->kind == STMT_BLOCK) return block_always_returns(last->as.block_stmt.block);
    if (last->kind == STMT_IF) {
        return last->as.if_stmt.else_block != NULL &&
               block_always_returns(last->as.if_stmt.then_block) &&
               block_always_returns(last->as.if_stmt.else_block);
    }
    return false;
}

static void check_block(Checker *c, Block *b);

/* One round of a loop: the condition, then the body. */
static void check_loop_round(Checker *c, Stmt *s) {
    Expr *condition = s->as.while_stmt.cond;
    TypeRef *condition_type = check_expr(c, condition, false);
    if (!condition_type) return;
    if (condition_type->kind != TY_BOOL || condition_type->borrow != BORROW_NONE) {
        fail_at(c, condition->line, condition->col, "'while' condition must be a 'bool'");
        return;
    }
    bool endless = condition->kind == EXPR_BOOL && condition->as.bool_val;
    if (!endless) record_moves(c, &c->loop->after);
    check_block(c, s->as.while_stmt.body);
    record_moves(c, &c->loop->next_round);
}

static CheckedLoop *find_checked_loop(const Checker *c, const Stmt *loop) {
    if (!c->loop) return NULL; /* only an outer loop repeats one */
    for (CheckedLoop *checked = c->checked_loops; checked; checked = checked->next) {
        if (checked->loop == loop) return checked;
    }
    return NULL;
}

/* Checks the body again until a round adds no new moves or references. */
static void check_loop(Checker *c, Stmt *s) {
    CheckedLoop *checked = find_checked_loop(c, s);
    if (checked) {
        MoveState entry = current_state(c);
        bool grew = merge_state(&checked->start, &entry);
        free_move_state(&entry);
        if (!grew) {
            resume_from(c, &checked->after);
            return;
        }
        resume_from(c, &checked->start);
    } else {
        checked = xcalloc(1, sizeof(CheckedLoop));
        checked->loop = s;
        checked->start = current_state(c);
        checked->after = new_move_state(c);
        checked->next = c->checked_loops;
        c->checked_loops = checked;
    }

    LoopPaths paths = {
        .next_round = new_move_state(c), .after = checked->after, .scope_depth = c->scope_depth
    };
    LoopPaths *outer_loop = c->loop;
    bool outer_next_round = c->in_next_round;
    c->loop = &paths;
    c->loop_depth++;
    check_loop_round(c, s);
    while (!c->err->has_error && merge_state(&checked->start, &paths.next_round)) {
        resume_from(c, &checked->start);
        c->in_next_round = true;
        check_loop_round(c, s);
    }
    c->loop_depth--;
    c->loop = outer_loop;
    c->in_next_round = outer_next_round;
    checked->after = paths.after;
    resume_from(c, &checked->after);
    free_move_state(&paths.next_round);
}

/* These return false when they fail, and nothing else tells the program. */
static void check_result_used(Checker *c, const Expr *call) {
    if (call->kind != EXPR_CALL) return;
    static const char *const functions[] = {"write_file", "append_file", "remove_file"};
    const Expr *callee = call->as.call.callee;
    const char *ignored = NULL;
    if (callee->kind == EXPR_IDENT) {
        for (size_t i = 0; i < sizeof(functions) / sizeof(functions[0]); i++) {
            if (str_eq(callee->as.ident.name, callee->as.ident.len, functions[i], strlen(functions[i]))) {
                ignored = functions[i];
            }
        }
    } else if (callee->kind == EXPR_FIELD && callee->as.field.object->resolved_type &&
               str_eq(callee->as.field.name, callee->as.field.len, "write", 5)) {
        TypeKind kind = callee->as.field.object->resolved_type->kind;
        if (kind == TY_FILE || kind == TY_SOCK) ignored = "write";
    }
    if (ignored) {
        fail_at(c, call->line, call->col, "the result of '%s' must be used: it is false when this fails", ignored);
    }
}

/* Checks a call again where it runs, with the moves made since the 'defer'. */
static void check_deferred_call(Checker *c, const DeferredCall *deferred) {
    for (size_t i = 0; i < deferred->var_count; i++) {
        VarEntry *variable = &c->vars[i];
        if (variable->is_moved && variable->move_line == deferred->own_moves[i]) variable->is_moved = false;
    }
    c->running_defer = deferred;
    check_expr(c, deferred->call, false);
    c->running_defer = NULL;
}

/* Checks the calls that run when the current path leaves the scopes from
 * 'min_depth' inward, last one first. */
static void check_leaving(Checker *c, int min_depth) {
    if (c->path_ended) return;
    for (size_t i = c->defer_count; i > 0 && c->defers[i - 1].scope_depth >= min_depth; i--) {
        check_deferred_call(c, &c->defers[i - 1]);
    }
}

static void check_stmt(Checker *c, Stmt *s) {
    if (!s || c->err->has_error) return;

    switch (s->kind) {
        case STMT_LET:
        case STMT_VAR: {
            TypeRef *init_t = check_fallible_expr(c, s->as.var_decl.init, true);
            if (!init_t) return;
            if (init_t->kind == TY_VOID && !init_t->can_fail) {
                fail_at(c, s->line, s->col, "cannot bind void expression to variable");
                return;
            }
            if (init_t->can_fail) {
                if (!s->as.var_decl.err_block) {
                    fail_at(c, s->line, s->col,
                            "fallible expression requires 'else <err> { ... }'");
                    return;
                }
                MoveState on_success = new_move_state(c);
                record_moves(c, &on_success);
                push_scope(c);
                TypeRef *et = make_simple_type(TY_STR);
                declare_var(c, s->as.var_decl.err_name, s->as.var_decl.err_name_len,
                            et, false, s->line, s->col);
                c->vars[c->var_count - 1].is_gen_slot = s->as.var_decl.err_is_gen_slot;
                free_type_copy(et);
                check_block(c, s->as.var_decl.err_block);
                pop_scope(c);
                resume_from(c, &on_success); /* the handler always returns */
                free_move_state(&on_success);
                if (c->err->has_error) return;
                if (!block_always_returns(s->as.var_decl.err_block)) {
                    fail_at(c, s->line, s->col,
                            "'else' error handler must return");
                    return;
                }
                init_t->can_fail = false;
                if (init_t->kind == TY_VOID) {
                    fail_at(c, s->line, s->col, "cannot bind void! expression to variable");
                    return;
                }
            } else if (s->as.var_decl.err_block) {
                fail_at(c, s->line, s->col,
                        "'else' error handler used on non-fallible expression");
                return;
            }
            if (init_t->borrow != BORROW_NONE) {
                init_t->is_gen = true;
                if (s->as.var_decl.init->kind == EXPR_BORROW) {
                    s->as.var_decl.init->as.borrow.emit_gen_ref = true;
                }
            }
            if (s->as.var_decl.type) {
                if (!validate_type_ref(c, s->as.var_decl.type, true, s->line, s->col)) return;
                if (s->as.var_decl.type->borrow != BORROW_NONE) {
                    s->as.var_decl.type->is_gen = true;
                }
                if (!types_equal_base(init_t, s->as.var_decl.type) ||
                    init_t->borrow != s->as.var_decl.type->borrow) {
                    fail_at(c, s->line, s->col,
                            "type mismatch declaring variable '%.*s'",
                            (int)s->as.var_decl.name_len, s->as.var_decl.name);
                    return;
                }
            }
            /* 'read r' of a saved reference copies it, so 'r' itself needs no slot. */
            if (init_t->borrow != BORROW_NONE) s->as.var_decl.is_gen_slot = false;
            bool *sources = new_variable_set(c);
            size_t source_count = c->var_count;
            add_sources(c, s->as.var_decl.init, sources);
            declare_var(c, s->as.var_decl.name, s->as.var_decl.name_len,
                        s->as.var_decl.type ? s->as.var_decl.type : init_t,
                        s->as.var_decl.is_mut, s->line, s->col);
            c->vars[c->var_count - 1].is_gen_slot = s->as.var_decl.is_gen_slot;
            for (size_t i = 0; i < source_count && !c->err->has_error; i++) {
                if (sources[i]) add_link(c, c->var_count - 1, i);
            }
            free(sources);
            break;
        }

        case STMT_ASSIGN: {
            Expr *target = s->as.assign.target;
            if (target->kind == EXPR_IDENT) {
                VarEntry *v = find_var(c, target->as.ident.name, target->as.ident.len);
                if (!v) {
                    fail_at(c, target->line, target->col, "undefined variable '%.*s'",
                            (int)target->as.ident.len, target->as.ident.name);
                    return;
                }
                if (!v->is_mut) {
                    fail_at(c, target->line, target->col,
                            "cannot assign to immutable variable '%.*s'",
                            (int)v->len, v->name);
                    return;
                }
                TypeRef *vt = check_expr(c, s->as.assign.value, true);
                if (!vt) return;
                if (!types_equal_base(vt, v->type) || vt->borrow != v->type->borrow) {
                    fail_at(c, s->line, s->col, "assignment type mismatch");
                    return;
                }
                if (v->type->borrow != BORROW_NONE) {
                    vt->is_gen = true;
                    if (s->as.assign.value->kind == EXPR_BORROW) {
                        s->as.assign.value->as.borrow.emit_gen_ref = true;
                    }
                }
                v->is_moved = false;
                bool *sources = new_variable_set(c);
                size_t position = (size_t)(v - c->vars);
                add_sources(c, s->as.assign.value, sources);
                size_t kept = 0;
                for (size_t i = 0; i < c->link_count; i++) {
                    if (c->links[i].variable != position) c->links[kept++] = c->links[i];
                }
                c->link_count = kept;
                for (size_t i = 0; i < c->var_count; i++) {
                    if (sources[i]) add_link(c, position, i);
                }
                free(sources);
                free_type_copy(target->resolved_type);
                target->resolved_type = clone_type(v->type);
                target->as.ident.is_gen_slot = v->is_gen_slot;
            } else if (target->kind == EXPR_FIELD && target->as.field.object->kind == EXPR_IDENT) {
                Expr *obj = target->as.field.object;
                VarEntry *v = find_var(c, obj->as.ident.name, obj->as.ident.len);
                if (!v) {
                    fail_at(c, obj->line, obj->col, "undefined variable '%.*s'",
                            (int)obj->as.ident.len, obj->as.ident.name);
                    return;
                }
                if (v->is_moved) {
                    fail_at(c, obj->line, obj->col, "use of moved variable '%.*s'",
                            (int)v->len, v->name);
                    return;
                }
                if (v->type->borrow == BORROW_VIEW) {
                    fail_at(c, target->line, target->col,
                            "cannot mutate field through read-only 'read' borrow '%.*s'",
                            (int)v->len, v->name);
                    return;
                }
                if (v->type->borrow == BORROW_NONE && !v->is_mut) {
                    fail_at(c, target->line, target->col,
                            "cannot mutate field of immutable 'let' variable '%.*s'",
                            (int)v->len, v->name);
                    return;
                }
                /* The value runs before the target. */
                TypeRef *vt = check_expr(c, s->as.assign.value, true);
                TypeRef *ft = check_expr(c, target, false);
                if (!ft || !vt) return;
                if (!types_equal_base(ft, vt) || vt->borrow != ft->borrow) {
                    fail_at(c, s->line, s->col, "field assignment type mismatch");
                    return;
                }
                if (ft->borrow != BORROW_NONE) {
                    vt->is_gen = true;
                    if (s->as.assign.value->kind == EXPR_BORROW) {
                        s->as.assign.value->as.borrow.emit_gen_ref = true;
                    }
                }
                link_stored_value(c, obj, s->as.assign.value);
            } else if (target->kind == EXPR_INDEX) {
                Expr *obj = target->as.index.object;
                if (obj->kind == EXPR_IDENT) {
                    VarEntry *v = find_var(c, obj->as.ident.name, obj->as.ident.len);
                    if (!v) {
                        fail_at(c, obj->line, obj->col, "undefined variable '%.*s'",
                                (int)obj->as.ident.len, obj->as.ident.name);
                        return;
                    }
                    if (v->is_moved) {
                        fail_at(c, obj->line, obj->col, "use of moved variable '%.*s'",
                                (int)v->len, v->name);
                        return;
                    }
                    if (v->type->borrow == BORROW_VIEW) {
                        fail_at(c, target->line, target->col,
                                "cannot mutate element through read-only 'read' list '%.*s'",
                                (int)v->len, v->name);
                        return;
                    }
                    if (v->type->borrow == BORROW_NONE && !v->is_mut) {
                        fail_at(c, target->line, target->col,
                                "cannot mutate element of immutable 'let' list '%.*s' (declare it with 'var')",
                                (int)v->len, v->name);
                        return;
                    }
                }
                /* The value runs before the target. */
                TypeRef *vt = check_expr(c, s->as.assign.value, true);
                if (!vt) return;
                TypeRef *et = check_expr(c, target, false);
                if (!et || !check_can_change_inside(c, obj, target, "mutate element of", "list")) return;
                if (!types_equal_base(et, vt) || vt->borrow != BORROW_NONE) {
                    fail_at(c, s->line, s->col, "list element assignment type mismatch");
                    return;
                }
                link_stored_value(c, obj, s->as.assign.value);
            } else {
                fail_at(c, target->line, target->col, "invalid assignment target");
            }
            break;
        }

        case STMT_EXPR: {
            TypeRef *et = check_fallible_expr(c, s->as.expr.expr, false);
            /* Only a call does something on its own. 'count == 2' or '!write_file(..)'
             * as a statement throws its value away, usually by mistake. */
            if (et && s->as.expr.expr->kind != EXPR_CALL) {
                fail_at(c, s->line, s->col, "this value is not used");
                break;
            }
            if (et && et->can_fail) {
                fail_at(c, s->line, s->col,
                        "fallible call result must be handled with 'let x = ... else err { ... }'");
            }
            if (et) check_result_used(c, s->as.expr.expr);
            break;
        }

        case STMT_RETURN: {
            if (c->cur_fn->ret_type->kind == TY_VOID && !c->cur_fn->ret_type->can_fail) {
                if (s->as.ret.value) {
                    fail_at(c, s->line, s->col, "void function cannot return a value");
                }
                check_leaving(c, 0);
                c->path_ended = true;
                return;
            }
            if (!s->as.ret.value) {
                fail_at(c, s->line, s->col, "non-void function must return a value");
                return;
            }
            c->returned = s->as.ret.value;
            TypeRef *rt = check_fallible_expr(c, s->as.ret.value, true);
            if (!rt) return;
            if (!c->cur_fn->ret_type->can_fail && rt->can_fail) {
                fail_at(c, s->line, s->col,
                        "cannot return fallible value from non-fallible function (use '-> T!' or handle with 'else')");
                return;
            }
            TypeRef expected = *c->cur_fn->ret_type;
            if (expected.can_fail && !rt->can_fail) {
                expected.can_fail = false;
            }
            if (!types_equal_base(rt, &expected) ||
                rt->borrow != c->cur_fn->ret_type->borrow) {
                fail_at(c, s->line, s->col, "return type mismatch in '%.*s'",
                        (int)c->cur_fn->name_len, c->cur_fn->name);
                return;
            }
            if (c->cur_fn->ret_type->borrow != BORROW_NONE) {
                rt->is_gen = true;
                if (s->as.ret.value->kind == EXPR_BORROW) {
                    s->as.ret.value->as.borrow.emit_gen_ref = true;
                }
            }
            check_leaving(c, 0);
            c->path_ended = true;
            break;
        }

        case STMT_IF: {
            TypeRef *ct = check_expr(c, s->as.if_stmt.cond, false);
            if (!ct) return;
            if (ct->kind != TY_BOOL || ct->borrow != BORROW_NONE) {
                fail_at(c, s->as.if_stmt.cond->line, s->as.if_stmt.cond->col,
                        "'if' condition must be a 'bool'");
                return;
            }
            MoveState before = new_move_state(c);
            MoveState after = new_move_state(c);
            record_moves(c, &before);
            check_block(c, s->as.if_stmt.then_block);
            record_moves(c, &after);
            resume_from(c, &before);
            if (s->as.if_stmt.else_block) {
                check_block(c, s->as.if_stmt.else_block);
            }
            record_moves(c, &after);
            resume_from(c, &after);
            free_move_state(&before);
            free_move_state(&after);
            break;
        }

        case STMT_WHILE: {
            check_loop(c, s);
            break;
        }

        case STMT_BREAK:
            if (c->loop_depth == 0) {
                fail_at(c, s->line, s->col, "'break' cannot be used outside a loop");
                return;
            }
            check_leaving(c, c->loop->scope_depth + 1);
            record_moves(c, &c->loop->after);
            c->path_ended = true;
            break;

        case STMT_CONTINUE:
            if (c->loop_depth == 0) {
                fail_at(c, s->line, s->col, "'continue' cannot be used outside a loop");
                return;
            }
            check_leaving(c, c->loop->scope_depth + 1);
            record_moves(c, &c->loop->next_round);
            c->path_ended = true;
            break;

        case STMT_DEFER: {
            if (s->as.defer_stmt.call->kind != EXPR_CALL) {
                fail_at(c, s->line, s->col, "'defer' expects a function or method call");
                return;
            }
            MoveState before = current_state(c);
            if (check_expr(c, s->as.defer_stmt.call, false)) check_result_used(c, s->as.defer_stmt.call);
            int *own_moves = before.move_lines;
            for (size_t i = 0; i < c->var_count; i++) {
                bool moved_here = c->vars[i].is_moved && own_moves[i] == 0;
                if (moved_here) c->vars[i].move_line = -c->vars[i].move_line;
                own_moves[i] = moved_here ? c->vars[i].move_line : 0;
            }
            free(before.links);
            if (c->defer_count == c->defer_cap) {
                c->defer_cap = c->defer_cap ? c->defer_cap * 2 : 8;
                c->defers = xrealloc(c->defers, c->defer_cap * sizeof(DeferredCall));
            }
            c->defers[c->defer_count++] = (DeferredCall){
                .call = s->as.defer_stmt.call, .own_moves = own_moves,
                .var_count = c->var_count, .scope_depth = c->scope_depth
            };
            break;
        }

        case STMT_SPAWN: {
            Expr *call = s->as.spawn_stmt.call;
            if (call->kind != EXPR_CALL || call->as.call.callee->kind != EXPR_IDENT) {
                fail_at(c, s->line, s->col, "'spawn' expects a direct function call");
                return;
            }
            FnDecl *fn = find_fn(c, call->as.call.callee->as.ident.name,
                                 call->as.call.callee->as.ident.len);
            if (!fn) {
                fail_at(c, s->line, s->col, "undefined function in spawn");
                return;
            }
            for (size_t i = 0; i < fn->param_count; i++) {
                if (type_contains_borrow(c, fn->params[i].type)) {
                    fail_at(c, s->line, s->col,
                            "cannot 'spawn' function '%.*s' with borrowed parameter (use ownership or 'pipe')",
                            (int)fn->name_len, fn->name);
                    return;
                }
                if (must_stay_in_task(c, fn->params[i].type)) {
                    fail_at(c, s->line, s->col,
                            "cannot pass 'arena' or 'file' into 'spawn'");
                    return;
                }
            }
            check_expr(c, call, false);
            s->as.spawn_stmt.spawn_id = ++c->next_spawn_id;
            break;
        }

        case STMT_BLOCK:
            check_block(c, s->as.block_stmt.block);
            break;
    }
}

static void check_block(Checker *c, Block *b) {
    push_scope(c);
    for (size_t i = 0; i < b->count && !c->err->has_error; i++) {
        check_stmt(c, b->stmts[i]);
    }
    check_leaving(c, c->scope_depth);
    while (c->defer_count > 0 && c->defers[c->defer_count - 1].scope_depth == c->scope_depth) {
        free(c->defers[--c->defer_count].own_moves);
    }
    pop_scope(c);
}

/* Only read and write references that escape become BeruGenRef. */

typedef struct EscapeBinding {
    const char *name;
    size_t len;
    Stmt *var_decl;     /* non-NULL for local variable */
    Param *param;       /* non-NULL for function parameter */
    Stmt *handler;      /* non-NULL for the error name in 'else err' */
    int depth;
} EscapeBinding;

typedef struct EscapeCtx {
    Program *prog;
    EscapeBinding *bindings;
    size_t count;
    size_t cap;
    int depth;
    bool changed;
} EscapeCtx;

static FnDecl *find_fn_prog(Program *prog, const char *name, size_t len) {
    for (size_t i = 0; i < prog->fn_count; i++) {
        if (str_eq(prog->fns[i]->name, prog->fns[i]->name_len, name, len)) {
            return prog->fns[i];
        }
    }
    return NULL;
}

static void esc_push(EscapeCtx *ec, const char *name, size_t len, Stmt *vd, Param *pm, Stmt *handler) {
    if (ec->count == ec->cap) {
        ec->cap = ec->cap ? ec->cap * 2 : 16;
        ec->bindings = xrealloc(ec->bindings, ec->cap * sizeof(EscapeBinding));
    }
    ec->bindings[ec->count].name = name;
    ec->bindings[ec->count].len = len;
    ec->bindings[ec->count].var_decl = vd;
    ec->bindings[ec->count].param = pm;
    ec->bindings[ec->count].handler = handler;
    ec->bindings[ec->count].depth = ec->depth;
    ec->count++;
}

static void esc_pop_depth(EscapeCtx *ec) {
    while (ec->count > 0 && ec->bindings[ec->count - 1].depth == ec->depth) {
        ec->count--;
    }
    ec->depth--;
}

static EscapeBinding *esc_find(EscapeCtx *ec, const char *name, size_t len) {
    for (size_t i = ec->count; i > 0; i--) {
        if (str_eq(ec->bindings[i - 1].name, ec->bindings[i - 1].len, name, len)) {
            return &ec->bindings[i - 1];
        }
    }
    return NULL;
}

static void esc_mark_expr(EscapeCtx *ec, Expr *e, bool escapes) {
    if (!e) return;
    switch (e->kind) {
        case EXPR_BORROW: {
            if (escapes) {
                if (!e->as.borrow.emit_gen_ref) {
                    e->as.borrow.emit_gen_ref = true;
                    ec->changed = true;
                }
                Expr *t = e->as.borrow.target;
                if (t && t->kind == EXPR_IDENT) {
                    EscapeBinding *b = esc_find(ec, t->as.ident.name, t->as.ident.len);
                    if (b) {
                        if (b->var_decl && !b->var_decl->as.var_decl.is_gen_slot) {
                            b->var_decl->as.var_decl.is_gen_slot = true;
                            ec->changed = true;
                        }
                        if (b->handler && !b->handler->as.var_decl.err_is_gen_slot) {
                            b->handler->as.var_decl.err_is_gen_slot = true;
                            ec->changed = true;
                        }
                        if (b->param && b->param->type->borrow == BORROW_NONE) {
                            if (!b->param->is_gen_slot) ec->changed = true;
                            b->param->is_gen_slot = true;
                        } else if (b->param && !b->param->is_gen) {
                            b->param->is_gen = true;
                            b->param->type->is_gen = true;
                            ec->changed = true;
                        }
                    }
                }
            }
            break;
        }
        case EXPR_IDENT:
            if (escapes) {
                EscapeBinding *b = esc_find(ec, e->as.ident.name, e->as.ident.len);
                if (b && b->param && b->param->type->borrow != BORROW_NONE && !b->param->is_gen) {
                    b->param->is_gen = true;
                    b->param->type->is_gen = true;
                    ec->changed = true;
                }
            }
            break;
        case EXPR_STRUCT_LIT: {
            StructDecl *sd = NULL;
            for (size_t i = 0; i < ec->prog->struct_count; i++) {
                if (str_eq(ec->prog->structs[i]->name, ec->prog->structs[i]->name_len,
                           e->as.struct_lit.name, e->as.struct_lit.name_len)) {
                    sd = ec->prog->structs[i];
                    break;
                }
            }
            for (size_t i = 0; i < e->as.struct_lit.init_count; i++) {
                FieldInit *fi = &e->as.struct_lit.inits[i];
                bool field_is_borrow = false;
                if (sd) {
                    Field *f = find_field(sd, fi->name, fi->name_len);
                    if (f && f->type->borrow != BORROW_NONE) {
                        field_is_borrow = true;
                    }
                }
                esc_mark_expr(ec, fi->value, field_is_borrow);
            }
            break;
        }
        case EXPR_CALL: {
            Expr *callee = e->as.call.callee;
            if (callee && callee->kind == EXPR_IDENT) {
                FnDecl *fn = find_fn_prog(ec->prog, callee->as.ident.name, callee->as.ident.len);
                if (fn) {
                    for (size_t i = 0; i < e->as.call.arg_count; i++) {
                        bool param_gen = (i < fn->param_count && fn->params[i].is_gen);
                        esc_mark_expr(ec, e->as.call.args[i], param_gen);
                    }
                    break;
                }
            }
            if (callee && callee->kind == EXPR_FIELD) esc_mark_expr(ec, callee->as.field.object, false);
            for (size_t i = 0; i < e->as.call.arg_count; i++) {
                esc_mark_expr(ec, e->as.call.args[i], false);
            }
            break;
        }
        case EXPR_UNARY:
            esc_mark_expr(ec, e->as.unary.operand, false);
            break;
        case EXPR_BINARY:
            esc_mark_expr(ec, e->as.binary.left, false);
            esc_mark_expr(ec, e->as.binary.right, false);
            break;
        case EXPR_FIELD:
            esc_mark_expr(ec, e->as.field.object, false);
            break;
        case EXPR_INDEX:
            esc_mark_expr(ec, e->as.index.object, false);
            esc_mark_expr(ec, e->as.index.index, false);
            break;
        case EXPR_PIPE_NEW:
            esc_mark_expr(ec, e->as.pipe_new.capacity, false);
            break;
        case EXPR_LIST_NEW:
            esc_mark_expr(ec, e->as.list_new.capacity, false);
            break;
        default:
            break;
    }
}

static void esc_mark_block(EscapeCtx *ec, Block *b);

static void esc_mark_stmt(EscapeCtx *ec, Stmt *s) {
    if (!s) return;
    switch (s->kind) {
        case STMT_LET:
        case STMT_VAR:
            esc_mark_expr(ec, s->as.var_decl.init, true);
            if (s->as.var_decl.err_block) {
                ec->depth++;
                esc_push(ec, s->as.var_decl.err_name, s->as.var_decl.err_name_len, NULL, NULL, s);
                esc_mark_block(ec, s->as.var_decl.err_block);
                esc_pop_depth(ec);
            }
            esc_push(ec, s->as.var_decl.name, s->as.var_decl.name_len, s, NULL, NULL);
            break;
        case STMT_ASSIGN: {
            /* A reference input given a new target is kept as a saved
             * reference: the new target may end while the input is in use. */
            Expr *target = s->as.assign.target;
            if (target->kind == EXPR_IDENT) {
                EscapeBinding *b = esc_find(ec, target->as.ident.name, target->as.ident.len);
                if (b && b->param && b->param->type->borrow != BORROW_NONE && !b->param->is_gen) {
                    b->param->is_gen = true;
                    b->param->type->is_gen = true;
                    ec->changed = true;
                }
            }
            esc_mark_expr(ec, target, false);
            esc_mark_expr(ec, s->as.assign.value, true);
            break;
        }
        case STMT_RETURN:
            esc_mark_expr(ec, s->as.ret.value, true);
            break;
        case STMT_EXPR:
            esc_mark_expr(ec, s->as.expr.expr, false);
            break;
        case STMT_IF:
            esc_mark_expr(ec, s->as.if_stmt.cond, false);
            esc_mark_block(ec, s->as.if_stmt.then_block);
            esc_mark_block(ec, s->as.if_stmt.else_block);
            break;
        case STMT_WHILE:
            esc_mark_expr(ec, s->as.while_stmt.cond, false);
            esc_mark_block(ec, s->as.while_stmt.body);
            break;
        case STMT_DEFER:
            esc_mark_expr(ec, s->as.defer_stmt.call, false);
            break;
        case STMT_SPAWN:
            esc_mark_expr(ec, s->as.spawn_stmt.call, false);
            break;
        case STMT_BLOCK:
            esc_mark_block(ec, s->as.block_stmt.block);
            break;
        case STMT_BREAK:
        case STMT_CONTINUE:
            break;
    }
}

static void esc_mark_block(EscapeCtx *ec, Block *b) {
    if (!b) return;
    ec->depth++;
    for (size_t i = 0; i < b->count; i++) {
        esc_mark_stmt(ec, b->stmts[i]);
    }
    esc_pop_depth(ec);
}

static void mark_escaping_borrows(Program *prog) {
    EscapeCtx ec;
    memset(&ec, 0, sizeof(ec));
    ec.prog = prog;
    do {
        ec.changed = false;
        for (size_t i = 0; i < prog->fn_count; i++) {
            FnDecl *fn = prog->fns[i];
            ec.count = 0;
            ec.depth = 1;
            for (size_t p = 0; p < fn->param_count; p++) {
                esc_push(&ec, fn->params[p].name, fn->params[p].name_len, NULL, &fn->params[p], NULL);
            }
            esc_mark_block(&ec, fn->body);
        }
    } while (ec.changed);
    free(ec.bindings);
}

/* Adds each struct to 'ordered' after the structs it contains: C needs them first. */
static bool struct_has_value_cycle(Checker *c, size_t idx, unsigned char *state,
                                   StructDecl **ordered, size_t *ordered_count) {
    if (state[idx] == 1) return true;
    if (state[idx] == 2) return false;
    state[idx] = 1;
    StructDecl *sd = c->prog->structs[idx];
    for (size_t f = 0; f < sd->field_count; f++) {
        TypeRef *ft = sd->fields[f].type;
        if (ft->kind == TY_STRUCT && ft->borrow == BORROW_NONE) {
            for (size_t j = 0; j < c->prog->struct_count; j++) {
                if (str_eq(c->prog->structs[j]->name, c->prog->structs[j]->name_len,
                           ft->name, ft->name_len)) {
                    if (struct_has_value_cycle(c, j, state, ordered, ordered_count)) return true;
                    break;
                }
            }
        }
    }
    state[idx] = 2;
    ordered[(*ordered_count)++] = sd;
    return false;
}

bool check_program(Program *prog, CheckError *err) {
    memset(err, 0, sizeof(*err));
    Checker c;
    memset(&c, 0, sizeof(c));
    c.prog = prog;
    c.err = err;

    /* A read or write field is stored as a generational reference. */
    for (size_t i = 0; i < prog->struct_count && !err->has_error; i++) {
        StructDecl *sd = prog->structs[i];
        c.file = sd->file;
        for (size_t j = i + 1; j < prog->struct_count; j++) {
            if (str_eq(sd->name, sd->name_len,
                       prog->structs[j]->name, prog->structs[j]->name_len)) {
                c.file = prog->structs[j]->file;
                fail_at(&c, prog->structs[j]->line, prog->structs[j]->col,
                        "duplicate struct '%.*s'", (int)sd->name_len, sd->name);
                goto done;
            }
        }
        for (size_t f = 0; f < sd->field_count; f++) {
            for (size_t earlier = 0; earlier < f; earlier++) {
                if (!str_eq(sd->fields[f].name, sd->fields[f].name_len,
                            sd->fields[earlier].name, sd->fields[earlier].name_len)) continue;
                fail_at(&c, sd->fields[f].line, sd->fields[f].col,
                        "field '%.*s' already declared in this struct",
                        (int)sd->fields[f].name_len, sd->fields[f].name);
                goto done;
            }
            if (!validate_type_ref(&c, sd->fields[f].type, true,
                                   sd->fields[f].line, sd->fields[f].col)) {
                goto done;
            }
            if (sd->fields[f].type->borrow != BORROW_NONE) {
                sd->fields[f].type->is_gen = true;
            }
        }
    }

    /* A struct may hold itself through read or write, never by value. */
    if (prog->struct_count > 0) {
        unsigned char *state = xcalloc(prog->struct_count, 1);
        StructDecl **ordered = xcalloc(prog->struct_count, sizeof(StructDecl *));
        size_t ordered_count = 0;
        for (size_t i = 0; i < prog->struct_count; i++) {
            if (state[i] == 0 && struct_has_value_cycle(&c, i, state, ordered, &ordered_count)) {
                StructDecl *sd = prog->structs[i];
                c.file = sd->file;
                fail_at(&c, sd->line, sd->col,
                        "recursive struct '%.*s' cannot contain itself by value (use 'read'/'write')",
                        (int)sd->name_len, sd->name);
                free(state);
                free(ordered);
                goto done;
            }
        }
        memcpy(prog->structs, ordered, prog->struct_count * sizeof(StructDecl *));
        free(state);
        free(ordered);
    }

    /* A returned read or write is a generational reference. */
    for (size_t i = 0; i < prog->fn_count && !err->has_error; i++) {
        FnDecl *fn = prog->fns[i];
        c.file = fn->file;
        /* A call would go to the built-in function, not to this one. */
        if (is_builtin_function(fn->name, fn->name_len)) {
            fail_at(&c, fn->line, fn->col, "'%.*s' is a built-in function; choose another name",
                    (int)fn->name_len, fn->name);
            goto done;
        }
        for (size_t j = i + 1; j < prog->fn_count; j++) {
            if (str_eq(fn->name, fn->name_len,
                       prog->fns[j]->name, prog->fns[j]->name_len)) {
                c.file = prog->fns[j]->file;
                fail_at(&c, prog->fns[j]->line, prog->fns[j]->col,
                        "duplicate function '%.*s'", (int)fn->name_len, fn->name);
                goto done;
            }
        }
        for (size_t p = 0; p < fn->param_count; p++) {
            if (!validate_type_ref(&c, fn->params[p].type, true,
                                   fn->params[p].line, fn->params[p].col)) {
                goto done;
            }
        }
        if ((fn->ret_type->kind != TY_VOID || fn->ret_type->borrow != BORROW_NONE) &&
            !validate_type_ref(&c, fn->ret_type, true, fn->line, fn->col)) {
            goto done;
        }
        if (fn->ret_type->can_fail && fn->ret_type->kind == TY_VOID) {
            fail_at(&c, fn->line, fn->col,
                    "void! is not yet supported; return a value type like int! or bool!");
            goto done;
        }
        if (fn->ret_type->borrow != BORROW_NONE) {
            fn->ret_type->is_gen = true;
        }
    }

    mark_escaping_borrows(prog);

    for (size_t i = 0; i < prog->fn_count && !err->has_error; i++) {
        FnDecl *fn = prog->fns[i];
        c.cur_fn = fn;
        c.file = fn->file;
        c.path_ended = false;
        push_scope(&c);
        for (size_t p = 0; p < fn->param_count; p++) {
            Param *param = &fn->params[p];
            bool is_mut = (param->type->borrow == BORROW_MUT);
            declare_var(&c, param->name, param->name_len, param->type,
                        is_mut, param->line, param->col);
            if (!err->has_error) c.vars[c.var_count - 1].is_gen_slot = param->is_gen_slot;
        }
        check_block(&c, fn->body);
        pop_scope(&c);
        if (fn->ret_type->kind != TY_VOID && !c.path_ended) {
            fail_at(&c, fn->line, fn->col, "function '%.*s' can end without returning a value",
                    (int)fn->name_len, fn->name);
        }
        while (c.checked_loops) {
            CheckedLoop *checked = c.checked_loops;
            c.checked_loops = checked->next;
            free_move_state(&checked->start);
            free_move_state(&checked->after);
            free(checked);
        }
    }

done:
    while (c.var_count > 0) {
        free_type_copy(c.vars[--c.var_count].type);
    }
    free(c.vars);
    free(c.links);
    free(c.defers);
    return !err->has_error;
}
