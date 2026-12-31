#ifndef BERU_AST_H
#define BERU_AST_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum TypeKind {
    TY_VOID = 0,
    TY_INT,
    TY_BOOL,
    TY_STR,
    TY_STRUCT,
    TY_PIPE,
    TY_LIST,
    TY_MAP,
    TY_ARENA,
    TY_FILE,
    TY_SOCK,
    TY_UNKNOWN
} TypeKind;

typedef enum BorrowKind {
    BORROW_NONE = 0,
    BORROW_VIEW,
    BORROW_MUT
} BorrowKind;

typedef struct TypeRef {
    TypeKind kind;
    BorrowKind borrow;
    bool is_gen;            /* true when borrow is represented as BeruGenRef */
    bool can_fail;          /* true for error union T! */
    const char *name;       /* for TY_STRUCT */
    size_t name_len;
    struct TypeRef *elem;   /* for TY_PIPE / TY_LIST / TY_MAP value */
    struct TypeRef *key;    /* for TY_MAP key */
} TypeRef;

typedef struct Field {
    const char *name;
    size_t name_len;
    TypeRef *type;
    int line;
    int col;
} Field;

typedef struct StructDecl {
    const char *name;
    size_t name_len;
    Field *fields;
    size_t field_count;
    bool strings_known;     /* has_strings has been worked out */
    bool has_strings;       /* a field, or a struct inside it, is a 'str' */
    bool owns_known;        /* owns has been worked out */
    bool owns;              /* a field, or a struct inside it, must be freed or closed */
    int line;
    int col;
    const char *file;       /* the file of a folder build it came from, else NULL */
} StructDecl;

typedef struct Param {
    const char *name;
    size_t name_len;
    TypeRef *type;
    bool is_gen;            /* true if param uses BeruGenRef */
    bool is_gen_slot;       /* true if a by-value param is stored in an BeruGenPool slot */
    int line;
    int col;
} Param;

typedef enum ExprKind {
    EXPR_INT = 0,
    EXPR_BOOL,
    EXPR_STR,
    EXPR_IDENT,
    EXPR_BORROW,      /* view x, mut x */
    EXPR_UNARY,       /* -x, !x */
    EXPR_BINARY,      /* a + b, a == b, etc. */
    EXPR_CALL,        /* f(args...) or obj.method(args...) */
    EXPR_FIELD,       /* obj.field */
    EXPR_INDEX,       /* list[idx] */
    EXPR_STRUCT_LIT,  /* Name { field: expr, ... } */
    EXPR_PIPE_NEW,    /* pipe(T) or pipe(T, cap) */
    EXPR_LIST_NEW,    /* []T() or []T(cap) */
    EXPR_MAP_NEW,     /* map[K]V() */
    EXPR_ARENA_NEW    /* arena() */
} ExprKind;

typedef enum BinOp {
    BIN_ADD = 0,
    BIN_SUB,
    BIN_MUL,
    BIN_DIV,
    BIN_MOD,
    BIN_EQ,
    BIN_NE,
    BIN_LT,
    BIN_LE,
    BIN_GT,
    BIN_GE,
    BIN_AND,
    BIN_OR
} BinOp;

typedef enum UnOp {
    UN_NEG = 0,
    UN_NOT,
    UN_TEXT     /* an int, bool or str inside text: "${value}" */
} UnOp;

typedef struct Expr Expr;

typedef struct FieldInit {
    const char *name;
    size_t name_len;
    Expr *value;
    int line;
    int col;
} FieldInit;

struct Expr {
    ExprKind kind;
    int line;
    int col;
    int height;     /* levels of expressions below and including this one */
    TypeRef *resolved_type;

    union {
        int64_t int_val;
        bool bool_val;
        struct {
            const char *ptr;
            size_t len;
        } str_val;
        struct {
            const char *name;
            size_t len;
            bool is_gen_slot;
        } ident;
        struct {
            BorrowKind kind;
            Expr *target;
            bool target_is_gen_slot;
            bool target_is_gen_param;
            bool emit_gen_ref;
        } borrow;
        struct {
            UnOp op;
            Expr *operand;
        } unary;
        struct {
            BinOp op;
            Expr *left;
            Expr *right;
        } binary;
        struct {
            Expr *callee;
            Expr **args;
            size_t arg_count;
            /* filled by checker for method calls */
            bool is_method;
            const char *method_name;
            size_t method_len;
            int moves_before;       /* checker: how many moves were made before the arguments */
            Expr *receiver;
        } call;
        struct {
            Expr *object;
            const char *name;
            size_t len;
        } field;
        struct {
            Expr *object;
            Expr *index;
        } index;
        struct {
            TypeRef *elem_type;
            Expr *capacity; /* optional */
        } list_new;
        struct {
            TypeRef *key_type;
            TypeRef *val_type;
        } map_new;
        struct {
            const char *name;
            size_t name_len;
            FieldInit *inits;
            size_t init_count;
        } struct_lit;
        struct {
            TypeRef *elem_type;
            Expr *capacity; /* optional */
        } pipe_new;
    } as;
};

typedef enum StmtKind {
    STMT_LET = 0,
    STMT_VAR,
    STMT_ASSIGN,
    STMT_EXPR,
    STMT_RETURN,
    STMT_IF,
    STMT_WHILE,
    STMT_BREAK,
    STMT_CONTINUE,
    STMT_DEFER,
    STMT_SPAWN,
    STMT_BLOCK
} StmtKind;

typedef struct Stmt Stmt;

typedef struct Block {
    Stmt **stmts;
    size_t count;
    int line;
    int col;
} Block;

struct Stmt {
    StmtKind kind;
    int line;
    int col;

    union {
        struct {
            const char *name;
            size_t name_len;
            TypeRef *type; /* optional */
            Expr *init;
            bool is_mut;
            bool is_gen_slot; /* true if local is stored in an BeruGenPool slot */
            int gen_pool_id;  /* pool id inside enclosing function */
            const char *err_name; /* optional `else <err_name> { ... }` */
            size_t err_name_len;
            bool err_is_gen_slot;
            Block *err_block;
        } var_decl;
        struct {
            Expr *target; /* ident or field */
            Expr *value;
        } assign;
        struct {
            Expr *expr;
        } expr;
        struct {
            Expr *value; /* optional */
        } ret;
        struct {
            Expr *cond;
            Block *then_block;
            Block *else_block; /* optional */
        } if_stmt;
        struct {
            Expr *cond;
            Block *body;
        } while_stmt;
        struct {
            Expr *call;
        } defer_stmt;
        struct {
            Expr *call;
            int spawn_id; /* assigned by checker/codegen */
        } spawn_stmt;
        struct {
            Block *block;
        } block_stmt;
    } as;
};

typedef struct FnDecl {
    const char *name;
    size_t name_len;
    Param *params;
    size_t param_count;
    TypeRef *ret_type;
    Block *body;
    int line;
    int col;
    const char *file;       /* the file of a folder build it came from, else NULL */
} FnDecl;

typedef struct Program {
    StructDecl **structs;
    size_t struct_count;
    FnDecl **fns;
    size_t fn_count;
    char **files;           /* a folder build's file names, owned here */
    size_t file_count;
} Program;

#endif /* BERU_AST_H */
