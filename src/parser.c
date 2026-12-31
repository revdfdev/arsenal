#include "parser.h"

#include <errno.h>
#include <stdarg.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define BERU_MAX_PARSE_DEPTH 256

/* Every later step walks expressions and 'else if' chains by recursion. These
 * keep the longest ones within the usual 8 MB stack. */
#define BERU_MAX_EXPR_HEIGHT 10000
#define BERU_MAX_ELSE_IFS 3000

typedef struct Parser {
    Lexer lex;
    Token prev;
    Token cur;
    Token next;
    ParseError *err;
    bool struct_lit_allowed;
    int depth;
    int prefixes;   /* '!', '-', 'read' and types being parsed inside each other */
    int else_ifs;   /* the same for 'else if' */
} Parser;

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

static void fail_at(Parser *p, int line, int col, const char *fmt, ...) {
    if (p->err->has_error) return;
    p->err->has_error = true;
    p->err->line = line;
    p->err->col = col;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(p->err->msg, sizeof(p->err->msg), fmt, ap);
    va_end(ap);
}

/* The lexer stops at a block comment that never closes; say so where it opens. */
static void check_comment_closed(Parser *p) {
    if (p->cur.kind == TOK_ERR && p->lex.comment_open && p->cur.len == 2 && memcmp(p->cur.start, "/*", 2) == 0) {
        fail_at(p, p->cur.line, p->cur.col, "comment is never closed");
    }
}

static Token advance_tok(Parser *p) {
    Token prev = p->cur;
    p->prev = prev;
    p->cur = p->next;
    p->next = lexer_next(&p->lex);
    check_comment_closed(p);
    return prev;
}

static bool check(const Parser *p, TokenKind k) {
    return p->cur.kind == k;
}

static bool match(Parser *p, TokenKind k) {
    if (p->cur.kind == k) {
        advance_tok(p);
        return true;
    }
    return false;
}

static Token expect(Parser *p, TokenKind k, const char *what) {
    if (p->cur.kind == k) {
        return advance_tok(p);
    }
    fail_at(p, p->cur.line, p->cur.col, "expected %s, got %s",
            what ? what : token_kind_name(k), token_kind_name(p->cur.kind));
    return p->cur;
}

static TypeRef *new_type(TypeKind kind) {
    TypeRef *t = xcalloc(1, sizeof(TypeRef));
    t->kind = kind;
    return t;
}

static Expr *new_expr(ExprKind kind, int line, int col) {
    Expr *e = xcalloc(1, sizeof(Expr));
    e->kind = kind;
    e->height = 1;
    e->line = line;
    e->col = col;
    return e;
}

/* Counts a part of an expression in its height. A part is NULL after an error. */
static void add_part(Parser *p, Expr *e, const Expr *part) {
    if (!part || part->height < e->height) return;
    e->height = part->height + 1;
    if (e->height > BERU_MAX_EXPR_HEIGHT) fail_at(p, e->line, e->col, "expression is too long");
}

static bool enter_prefix(Parser *p) {
    if (p->prefixes >= BERU_MAX_EXPR_HEIGHT) {
        fail_at(p, p->cur.line, p->cur.col, "expression is too long");
        return false;
    }
    p->prefixes++;
    return true;
}

static Stmt *new_stmt(StmtKind kind, int line, int col) {
    Stmt *s = xcalloc(1, sizeof(Stmt));
    s->kind = kind;
    s->line = line;
    s->col = col;
    return s;
}

static void free_type(TypeRef *t);

static TypeRef *parse_type_inner(Parser *p);

static TypeRef *parse_type(Parser *p) {
    if (!enter_prefix(p)) return NULL;
    TypeRef *type = parse_type_inner(p);
    p->prefixes--;
    return type;
}

static TypeRef *parse_type_inner(Parser *p) {
    BorrowKind borrow = BORROW_NONE;
    if (match(p, TOK_VIEW)) {
        borrow = BORROW_VIEW;
    } else if (match(p, TOK_MUT)) {
        borrow = BORROW_MUT;
    }

    TypeRef *t = NULL;
    if (match(p, TOK_TY_INT)) {
        t = new_type(TY_INT);
    } else if (match(p, TOK_TY_BOOL)) {
        t = new_type(TY_BOOL);
    } else if (match(p, TOK_TY_STR)) {
        t = new_type(TY_STR);
    } else if (match(p, TOK_TY_VOID)) {
        t = new_type(TY_VOID);
    } else if (match(p, TOK_ARENA)) {
        t = new_type(TY_ARENA);
    } else if (match(p, TOK_FILE)) {
        t = new_type(TY_FILE);
    } else if (match(p, TOK_SOCK)) {
        t = new_type(TY_SOCK);
    } else if (match(p, TOK_PIPE)) {
        t = new_type(TY_PIPE);
        t->elem = parse_type(p);
        if (!t->elem) {
            free(t);
            return NULL;
        }
    } else if (match(p, TOK_MAP)) {
        expect(p, TOK_LBRACKET, "'['");
        TypeRef *kt = parse_type(p);
        expect(p, TOK_RBRACKET, "']'");
        TypeRef *vt = parse_type(p);
        if (!kt || !vt) {
            free_type(kt);
            free_type(vt);
            return NULL;
        }
        t = new_type(TY_MAP);
        t->key = kt;
        t->elem = vt;
    } else if (match(p, TOK_LBRACKET)) {
        expect(p, TOK_RBRACKET, "']'");
        t = new_type(TY_LIST);
        t->elem = parse_type(p);
        if (!t->elem) {
            free(t);
            return NULL;
        }
    } else if (check(p, TOK_IDENT)) {
        Token id = advance_tok(p);
        t = new_type(TY_STRUCT);
        t->name = id.start;
        t->name_len = id.len;
    } else {
        fail_at(p, p->cur.line, p->cur.col, "expected type, got %s",
                token_kind_name(p->cur.kind));
        return NULL;
    }

    t->borrow = borrow;
    return t;
}

static Expr *parse_expr(Parser *p);

/* Reads up to 'max' digits in this base and moves 'text' past them. */
static unsigned long read_digits(const char **text, const char *end, int base, int max, int *count) {
    unsigned long value = 0;
    for (*count = 0; *text < end && *count < max; (*text)++, (*count)++) {
        char c = **text;
        int digit = c >= '0' && c <= '9' ? c - '0'
                  : c >= 'a' && c <= 'f' ? c - 'a' + 10
                  : c >= 'A' && c <= 'F' ? c - 'A' + 10 : 16;
        if (digit >= base) break;
        value = value * (unsigned long)base + (unsigned long)digit;
    }
    return value;
}

/* A zero byte ends a text, so the rest of it would be lost. */
static bool is_zero_escape(const char *text, const char *end) {
    int count = 0;
    if (*text == 'x') {
        text++;
        return read_digits(&text, end, 16, 1, &count) == 0 && count > 0 &&
               read_digits(&text, end, 16, INT_MAX, &count) == 0;
    }
    return read_digits(&text, end, 8, 3, &count) == 0 && count > 0;
}

/* Escapes go to the C compiler as they are, so only those C knows are accepted.
 * 'text' is just after the backslash. */
static bool is_valid_escape(const char *text, const char *end) {
    char kind = *text;
    int count = 0;
    if (memchr("abfnrtv\\\"'?", kind, 11)) return true;
    if (kind >= '0' && kind <= '7') return read_digits(&text, end, 8, 3, &count) <= 0xff;
    text++;
    if (kind == 'x') {
        /* C takes every hex digit that follows. */
        unsigned long value = read_digits(&text, end, 16, 1, &count);
        if (count == 0) return false;
        while (count > 0 && value <= 0xff) {
            unsigned long digit = read_digits(&text, end, 16, 1, &count);
            if (count > 0) value = value * 16 + digit;
        }
        return value <= 0xff;
    }
    if (kind != 'u' && kind != 'U') return false;
    int needed = kind == 'u' ? 4 : 8;
    unsigned long value = read_digits(&text, end, 16, needed, &count);
    return count == needed && value >= 0xa0 && value <= 0x10ffff && (value < 0xd800 || value > 0xdfff);
}

/* Checks the escapes in one plain part of a text. */
static bool check_escapes(Parser *p, Token t, const char *text, const char *end) {
    for (; text < end; text++) {
        if (*text != '\\') continue;
        text++;
        if (!is_valid_escape(text, end)) {
            fail_at(p, t.line, t.col, "invalid escape '\\%c' in text", *text);
            return false;
        }
        if (is_zero_escape(text, end)) {
            fail_at(p, t.line, t.col, "text cannot contain a zero byte ('\\%c'): it would end there", *text);
            return false;
        }
    }
    return true;
}

static Expr *make_bin(Parser *p, BinOp op, Expr *l, Expr *r, int line, int col);

/* A plain part of a text, or NULL when it is empty or has a bad escape. */
static Expr *text_part(Parser *p, Token t, const char *from, const char *to) {
    if (!check_escapes(p, t, from, to) || from == to) return NULL;
    Expr *e = new_expr(EXPR_STR, t.line, t.col);
    e->as.str_val.ptr = from;
    e->as.str_val.len = (size_t)(to - from);
    return e;
}

static Expr *join_text(Parser *p, Token t, Expr *text, Expr *part) {
    if (!part) return text;
    if (!text) return part;
    return make_bin(p, BIN_ADD, text, part, t.line, t.col);
}

/* Parses the '${ }' that starts at 'value' and gives its value as text.
 * 'value' moves to the closing '}'. */
static Expr *parse_text_value(Parser *p, Token t, const char **value, const char *end) {
    const char *code = *value + 2;
    int col = t.col + (int)(*value - t.start);
    Parser inner = { .err = p->err, .struct_lit_allowed = true, .depth = p->depth, .prefixes = p->prefixes };
    lexer_init(&inner.lex, code, (size_t)(end - code));
    inner.lex.line = t.line;
    inner.lex.col = col + 2;
    inner.cur = lexer_next(&inner.lex);
    inner.next = lexer_next(&inner.lex);
    check_comment_closed(&inner);
    if (inner.cur.kind == TOK_RBRACE) {
        fail_at(p, t.line, col, "empty '${}' in text");
        return NULL;
    }
    Expr *operand = parse_expr(&inner);
    if (p->err->has_error) return NULL;
    if (inner.cur.kind != TOK_RBRACE) {
        fail_at(p, inner.cur.line, inner.cur.col, "expected '}' after the value in text, got '%.*s'",
                (int)inner.cur.len, inner.cur.start);
        return NULL;
    }
    *value = inner.cur.start;
    Expr *e = new_expr(EXPR_UNARY, t.line, col);
    e->as.unary.op = UN_TEXT;
    e->as.unary.operand = operand;
    add_part(p, e, operand);
    return e;
}

/* Text with values in it, "age ${age}", becomes its parts joined with '+'. */
static Expr *parse_text(Parser *p, Token t) {
    const char *end = t.start + t.len - 1; /* the closing quote */
    const char *part = t.start + 1;
    Expr *text = NULL;
    for (const char *at = part; at < end && !p->err->has_error; at++) {
        if (*at == '\\' && at[1] == '$') {
            /* '\$' is a plain '$', so the next part starts at the '$'. */
            text = join_text(p, t, text, text_part(p, t, part, at));
            part = ++at;
        } else if (*at == '\\') {
            at++;
        } else if (*at == '$' && at[1] == '{') {
            text = join_text(p, t, text, text_part(p, t, part, at));
            text = join_text(p, t, text, parse_text_value(p, t, &at, end));
            part = at + 1;
        }
    }
    if (!p->err->has_error) text = join_text(p, t, text, text_part(p, t, part, end));
    if (p->err->has_error) return NULL;
    if (!text) {
        text = new_expr(EXPR_STR, t.line, t.col);
        text->as.str_val.ptr = part;
    }
    return text;
}

static Expr *parse_primary(Parser *p) {
    if (p->err->has_error) return NULL;

    Token t = p->cur;

    if (match(p, TOK_VIEW)) {
        if (!enter_prefix(p)) return NULL;
        Expr *target = parse_primary(p);
        p->prefixes--;
        if (!target) return NULL;
        Expr *e = new_expr(EXPR_BORROW, t.line, t.col);
        e->as.borrow.kind = BORROW_VIEW;
        e->as.borrow.target = target;
        add_part(p, e, target);
        return e;
    }

    if (match(p, TOK_MUT)) {
        if (!enter_prefix(p)) return NULL;
        Expr *target = parse_primary(p);
        p->prefixes--;
        if (!target) return NULL;
        Expr *e = new_expr(EXPR_BORROW, t.line, t.col);
        e->as.borrow.kind = BORROW_MUT;
        e->as.borrow.target = target;
        add_part(p, e, target);
        return e;
    }

    if (match(p, TOK_INT)) {
        char buf[64];
        if (t.len >= sizeof(buf)) {
            fail_at(p, t.line, t.col, "integer literal too long");
            return NULL;
        }
        memcpy(buf, t.start, t.len);
        buf[t.len] = '\0';
        errno = 0;
        char *end = NULL;
        long long val = strtoll(buf, &end, 10);
        if (errno != 0 || !end || *end != '\0') {
            fail_at(p, t.line, t.col, "integer literal out of range");
            return NULL;
        }
        Expr *e = new_expr(EXPR_INT, t.line, t.col);
        e->as.int_val = (int64_t)val;
        return e;
    }

    if (match(p, TOK_TRUE)) {
        Expr *e = new_expr(EXPR_BOOL, t.line, t.col);
        e->as.bool_val = true;
        return e;
    }

    if (match(p, TOK_FALSE)) {
        Expr *e = new_expr(EXPR_BOOL, t.line, t.col);
        e->as.bool_val = false;
        return e;
    }

    if (match(p, TOK_STRING)) return parse_text(p, t);

    if (match(p, TOK_ARENA)) {
        expect(p, TOK_LPAREN, "'('");
        expect(p, TOK_RPAREN, "')'");
        return new_expr(EXPR_ARENA_NEW, t.line, t.col);
    }

    if (match(p, TOK_PIPE)) {
        expect(p, TOK_LPAREN, "'('");
        TypeRef *elem = parse_type(p);
        if (!elem) return NULL;
        Expr *cap = NULL;
        if (match(p, TOK_COMMA)) {
            cap = parse_expr(p);
        }
        expect(p, TOK_RPAREN, "')'");
        Expr *e = new_expr(EXPR_PIPE_NEW, t.line, t.col);
        e->as.pipe_new.elem_type = elem;
        e->as.pipe_new.capacity = cap;
        add_part(p, e, cap);
        return e;
    }

    if (match(p, TOK_MAP)) {
        expect(p, TOK_LBRACKET, "'['");
        TypeRef *kt = parse_type(p);
        expect(p, TOK_RBRACKET, "']'");
        TypeRef *vt = parse_type(p);
        expect(p, TOK_LPAREN, "'('");
        expect(p, TOK_RPAREN, "')'");
        Expr *e = new_expr(EXPR_MAP_NEW, t.line, t.col);
        e->as.map_new.key_type = kt;
        e->as.map_new.val_type = vt;
        return e;
    }

    if (match(p, TOK_LBRACKET)) {
        expect(p, TOK_RBRACKET, "']'");
        TypeRef *elem = parse_type(p);
        if (!elem) return NULL;
        expect(p, TOK_LPAREN, "'('");
        Expr *cap = NULL;
        if (!check(p, TOK_RPAREN)) {
            cap = parse_expr(p);
        }
        expect(p, TOK_RPAREN, "')'");
        Expr *e = new_expr(EXPR_LIST_NEW, t.line, t.col);
        e->as.list_new.elem_type = elem;
        e->as.list_new.capacity = cap;
        add_part(p, e, cap);
        return e;
    }

    if (match(p, TOK_LPAREN)) {
        bool saved = p->struct_lit_allowed;
        p->struct_lit_allowed = true;
        Expr *inner = parse_expr(p);
        p->struct_lit_allowed = saved;
        expect(p, TOK_RPAREN, "')'");
        return inner;
    }

    if (match(p, TOK_IDENT)) {
        if (p->struct_lit_allowed && check(p, TOK_LBRACE)) {
            advance_tok(p);
            Expr *e = new_expr(EXPR_STRUCT_LIT, t.line, t.col);
            e->as.struct_lit.name = t.start;
            e->as.struct_lit.name_len = t.len;

            FieldInit *inits = NULL;
            size_t count = 0;
            size_t cap = 0;
            if (!check(p, TOK_RBRACE)) {
                for (;;) {
                    Token fname = expect(p, TOK_IDENT, "field name");
                    expect(p, TOK_COLON, "':'");
                    bool saved = p->struct_lit_allowed;
                    p->struct_lit_allowed = true;
                    Expr *val = parse_expr(p);
                    p->struct_lit_allowed = saved;
                    if (count == cap) {
                        cap = cap ? cap * 2 : 4;
                        inits = xrealloc(inits, cap * sizeof(FieldInit));
                    }
                    inits[count].name = fname.start;
                    inits[count].name_len = fname.len;
                    inits[count].value = val;
                    add_part(p, e, val);
                    inits[count].line = fname.line;
                    inits[count].col = fname.col;
                    count++;
                    if (!match(p, TOK_COMMA)) break;
                    if (check(p, TOK_RBRACE)) break;
                }
            }
            expect(p, TOK_RBRACE, "'}'");
            e->as.struct_lit.inits = inits;
            e->as.struct_lit.init_count = count;
            return e;
        }
        Expr *e = new_expr(EXPR_IDENT, t.line, t.col);
        e->as.ident.name = t.start;
        e->as.ident.len = t.len;
        return e;
    }

    fail_at(p, t.line, t.col, "expected expression, got %s", token_kind_name(t.kind));
    return NULL;
}

static Expr *parse_postfix(Parser *p) {
    Expr *expr = parse_primary(p);
    if (!expr || p->err->has_error) return expr;

    while (!p->err->has_error) {
        if (match(p, TOK_DOT)) {
            Token field;
            if (check(p, TOK_VIEW) || check(p, TOK_MUT)) {
                field = advance_tok(p);
            } else {
                field = expect(p, TOK_IDENT, "field or method name");
            }
            Expr *f = new_expr(EXPR_FIELD, field.line, field.col);
            f->as.field.object = expr;
            add_part(p, f, expr);
            f->as.field.name = field.start;
            f->as.field.len = field.len;
            expr = f;
        } else if (match(p, TOK_LBRACKET)) {
            int line = p->cur.line;
            int col = p->cur.col;
            bool saved = p->struct_lit_allowed;
            p->struct_lit_allowed = true;
            Expr *idx = parse_expr(p);
            p->struct_lit_allowed = saved;
            expect(p, TOK_RBRACKET, "']'");
            Expr *ix = new_expr(EXPR_INDEX, line, col);
            ix->as.index.object = expr;
            ix->as.index.index = idx;
            add_part(p, ix, expr);
            add_part(p, ix, idx);
            expr = ix;
        } else if (match(p, TOK_LPAREN)) {
            int line = p->cur.line;
            int col = p->cur.col;
            Expr **args = NULL;
            size_t count = 0;
            size_t cap = 0;
            bool saved = p->struct_lit_allowed;
            p->struct_lit_allowed = true;
            if (!check(p, TOK_RPAREN)) {
                for (;;) {
                    Expr *a = parse_expr(p);
                    if (count == cap) {
                        cap = cap ? cap * 2 : 4;
                        args = xrealloc(args, cap * sizeof(Expr *));
                    }
                    args[count++] = a;
                    if (!match(p, TOK_COMMA)) break;
                }
            }
            p->struct_lit_allowed = saved;
            expect(p, TOK_RPAREN, "')'");

            Expr *call = new_expr(EXPR_CALL, line, col);
            call->as.call.callee = expr;
            add_part(p, call, expr);
            for (size_t i = 0; i < count; i++) add_part(p, call, args[i]);
            call->as.call.args = args;
            call->as.call.arg_count = count;
            expr = call;
        } else {
            break;
        }
    }
    return expr;
}

static Expr *parse_unary(Parser *p) {
    Token t = p->cur;
    if (match(p, TOK_MINUS)) {
        /* The smallest number: without its sign it is too big. */
        const char smallest[] = "9223372036854775808";
        if (check(p, TOK_INT) && p->cur.len == strlen(smallest) &&
            memcmp(p->cur.start, smallest, p->cur.len) == 0) {
            advance_tok(p);
            Expr *number = new_expr(EXPR_INT, t.line, t.col);
            number->as.int_val = INT64_MIN;
            return number;
        }
        if (!enter_prefix(p)) return NULL;
        Expr *op = parse_unary(p);
        p->prefixes--;
        Expr *e = new_expr(EXPR_UNARY, t.line, t.col);
        e->as.unary.op = UN_NEG;
        e->as.unary.operand = op;
        add_part(p, e, op);
        return e;
    }
    if (match(p, TOK_BANG)) {
        if (!enter_prefix(p)) return NULL;
        Expr *op = parse_unary(p);
        p->prefixes--;
        Expr *e = new_expr(EXPR_UNARY, t.line, t.col);
        e->as.unary.op = UN_NOT;
        e->as.unary.operand = op;
        add_part(p, e, op);
        return e;
    }
    return parse_postfix(p);
}

static Expr *make_bin(Parser *p, BinOp op, Expr *l, Expr *r, int line, int col) {
    Expr *e = new_expr(EXPR_BINARY, line, col);
    e->as.binary.op = op;
    e->as.binary.left = l;
    e->as.binary.right = r;
    add_part(p, e, l);
    add_part(p, e, r);
    return e;
}

static Expr *parse_mul(Parser *p) {
    Expr *l = parse_unary(p);
    while (!p->err->has_error) {
        Token t = p->cur;
        if (match(p, TOK_STAR))         l = make_bin(p, BIN_MUL, l, parse_unary(p), t.line, t.col);
        else if (match(p, TOK_SLASH))   l = make_bin(p, BIN_DIV, l, parse_unary(p), t.line, t.col);
        else if (match(p, TOK_PERCENT)) l = make_bin(p, BIN_MOD, l, parse_unary(p), t.line, t.col);
        else break;
    }
    return l;
}

static Expr *parse_add(Parser *p) {
    Expr *l = parse_mul(p);
    while (!p->err->has_error) {
        Token t = p->cur;
        if (match(p, TOK_PLUS))       l = make_bin(p, BIN_ADD, l, parse_mul(p), t.line, t.col);
        else if (match(p, TOK_MINUS)) l = make_bin(p, BIN_SUB, l, parse_mul(p), t.line, t.col);
        else break;
    }
    return l;
}

static Expr *parse_cmp(Parser *p) {
    Expr *l = parse_add(p);
    while (!p->err->has_error) {
        Token t = p->cur;
        if (match(p, TOK_LT))      l = make_bin(p, BIN_LT, l, parse_add(p), t.line, t.col);
        else if (match(p, TOK_LE)) l = make_bin(p, BIN_LE, l, parse_add(p), t.line, t.col);
        else if (match(p, TOK_GT)) l = make_bin(p, BIN_GT, l, parse_add(p), t.line, t.col);
        else if (match(p, TOK_GE)) l = make_bin(p, BIN_GE, l, parse_add(p), t.line, t.col);
        else break;
    }
    return l;
}

static Expr *parse_eq(Parser *p) {
    Expr *l = parse_cmp(p);
    while (!p->err->has_error) {
        Token t = p->cur;
        if (match(p, TOK_EQ))      l = make_bin(p, BIN_EQ, l, parse_cmp(p), t.line, t.col);
        else if (match(p, TOK_NE)) l = make_bin(p, BIN_NE, l, parse_cmp(p), t.line, t.col);
        else break;
    }
    return l;
}

static Expr *parse_and(Parser *p) {
    Expr *l = parse_eq(p);
    while (!p->err->has_error) {
        Token t = p->cur;
        if (match(p, TOK_AND)) l = make_bin(p, BIN_AND, l, parse_eq(p), t.line, t.col);
        else break;
    }
    return l;
}

static Expr *parse_or(Parser *p) {
    Expr *l = parse_and(p);
    while (!p->err->has_error) {
        Token t = p->cur;
        if (match(p, TOK_OR)) l = make_bin(p, BIN_OR, l, parse_and(p), t.line, t.col);
        else break;
    }
    return l;
}

static Expr *parse_expr(Parser *p) {
    if (p->depth >= BERU_MAX_PARSE_DEPTH) {
        fail_at(p, p->cur.line, p->cur.col, "maximum nesting depth exceeded");
        return NULL;
    }
    p->depth++;
    Expr *e = parse_or(p);
    p->depth--;
    return e;
}

static Block *parse_block(Parser *p);

/* A statement ends at ';', '}', the end of the file or the end of its line.
 * Anything else on the same line, such as the b in 'let sum = a b', is a typo. */
static void end_statement(Parser *p) {
    if (match(p, TOK_SEMI) || check(p, TOK_RBRACE) || check(p, TOK_EOF)) return;
    if (p->cur.line != p->prev.line) return;
    fail_at(p, p->cur.line, p->cur.col, "expected a new line or ';' before '%.*s'",
            (int)p->cur.len, p->cur.start);
}

static Stmt *parse_stmt(Parser *p) {
    if (p->err->has_error) return NULL;
    Token t = p->cur;

    if (match(p, TOK_LET) || match(p, TOK_VAR)) {
        bool is_mut = (t.kind == TOK_VAR);
        Token name = expect(p, TOK_IDENT, "variable name");
        TypeRef *ty = NULL;
        if (match(p, TOK_COLON)) {
            ty = parse_type(p);
        }
        expect(p, TOK_ASSIGN, "'='");
        Expr *init = parse_expr(p);
        const char *err_name = NULL;
        size_t err_name_len = 0;
        Block *err_block = NULL;
        if (match(p, TOK_ELSE)) {
            Token en = expect(p, TOK_IDENT, "error variable name");
            err_name = en.start;
            err_name_len = en.len;
            err_block = parse_block(p);
        }
        end_statement(p);
        Stmt *s = new_stmt(is_mut ? STMT_VAR : STMT_LET, t.line, t.col);
        s->as.var_decl.name = name.start;
        s->as.var_decl.name_len = name.len;
        s->as.var_decl.type = ty;
        s->as.var_decl.init = init;
        s->as.var_decl.is_mut = is_mut;
        s->as.var_decl.err_name = err_name;
        s->as.var_decl.err_name_len = err_name_len;
        s->as.var_decl.err_block = err_block;
        return s;
    }

    if (match(p, TOK_RETURN)) {
        Expr *val = NULL;
        if (!check(p, TOK_SEMI) && !check(p, TOK_RBRACE) && !check(p, TOK_EOF) &&
            p->cur.line == t.line) {
            val = parse_expr(p);
        }
        end_statement(p);
        Stmt *s = new_stmt(STMT_RETURN, t.line, t.col);
        s->as.ret.value = val;
        return s;
    }

    if (match(p, TOK_IF)) {
        bool saved = p->struct_lit_allowed;
        p->struct_lit_allowed = false;
        Expr *cond = parse_expr(p);
        p->struct_lit_allowed = saved;
        Block *then_b = parse_block(p);
        Block *else_b = NULL;
        if (match(p, TOK_ELSE)) {
            if (check(p, TOK_IF)) {
                if (p->else_ifs >= BERU_MAX_ELSE_IFS) {
                    fail_at(p, p->cur.line, p->cur.col, "too many 'else if' branches");
                }
                p->else_ifs++;
                Stmt *nested = p->err->has_error ? NULL : parse_stmt(p);
                p->else_ifs--;
                else_b = xcalloc(1, sizeof(Block));
                else_b->stmts = xcalloc(1, sizeof(Stmt *));
                else_b->stmts[0] = nested;
                else_b->count = 1;
                else_b->line = nested ? nested->line : t.line;
                else_b->col = nested ? nested->col : t.col;
            } else {
                else_b = parse_block(p);
            }
        }
        Stmt *s = new_stmt(STMT_IF, t.line, t.col);
        s->as.if_stmt.cond = cond;
        s->as.if_stmt.then_block = then_b;
        s->as.if_stmt.else_block = else_b;
        return s;
    }

    if (match(p, TOK_WHILE) || match(p, TOK_FOR)) {
        Expr *cond = NULL;
        if (check(p, TOK_LBRACE)) {
            cond = new_expr(EXPR_BOOL, t.line, t.col);
            cond->as.bool_val = true;
        } else {
            bool saved = p->struct_lit_allowed;
            p->struct_lit_allowed = false;
            cond = parse_expr(p);
            p->struct_lit_allowed = saved;
        }
        Block *body = parse_block(p);
        Stmt *s = new_stmt(STMT_WHILE, t.line, t.col);
        s->as.while_stmt.cond = cond;
        s->as.while_stmt.body = body;
        return s;
    }

    if (match(p, TOK_BREAK)) {
        end_statement(p);
        return new_stmt(STMT_BREAK, t.line, t.col);
    }

    if (match(p, TOK_CONTINUE)) {
        end_statement(p);
        return new_stmt(STMT_CONTINUE, t.line, t.col);
    }

    if (match(p, TOK_DEFER)) {
        Expr *call = parse_expr(p);
        end_statement(p);
        Stmt *s = new_stmt(STMT_DEFER, t.line, t.col);
        s->as.defer_stmt.call = call;
        return s;
    }

    if (match(p, TOK_SPAWN)) {
        Expr *call = parse_expr(p);
        end_statement(p);
        Stmt *s = new_stmt(STMT_SPAWN, t.line, t.col);
        s->as.spawn_stmt.call = call;
        return s;
    }

    if (check(p, TOK_LBRACE)) {
        Block *b = parse_block(p);
        Stmt *s = new_stmt(STMT_BLOCK, t.line, t.col);
        s->as.block_stmt.block = b;
        return s;
    }

    Expr *expr = parse_expr(p);
    if (match(p, TOK_ASSIGN)) {
        Expr *val = parse_expr(p);
        end_statement(p);
        Stmt *s = new_stmt(STMT_ASSIGN, t.line, t.col);
        s->as.assign.target = expr;
        s->as.assign.value = val;
        return s;
    }

    end_statement(p);
    Stmt *s = new_stmt(STMT_EXPR, t.line, t.col);
    s->as.expr.expr = expr;
    return s;
}

static Block *parse_block(Parser *p) {
    if (p->depth >= BERU_MAX_PARSE_DEPTH) {
        fail_at(p, p->cur.line, p->cur.col, "maximum nesting depth exceeded");
        return NULL;
    }
    p->depth++;
    Token open = expect(p, TOK_LBRACE, "'{'");
    Block *b = xcalloc(1, sizeof(Block));
    b->line = open.line;
    b->col = open.col;
    size_t cap = 0;
    while (!check(p, TOK_RBRACE) && !check(p, TOK_EOF) && !p->err->has_error) {
        Stmt *s = parse_stmt(p);
        if (b->count == cap) {
            cap = cap ? cap * 2 : 8;
            b->stmts = xrealloc(b->stmts, cap * sizeof(Stmt *));
        }
        b->stmts[b->count++] = s;
    }
    expect(p, TOK_RBRACE, "'}'");
    p->depth--;
    return b;
}

static StructDecl *parse_struct(Parser *p) {
    Token kw = expect(p, TOK_STRUCT, "'struct'");
    Token name = expect(p, TOK_IDENT, "struct name");
    expect(p, TOK_LBRACE, "'{'");
    StructDecl *sd = xcalloc(1, sizeof(StructDecl));
    sd->name = name.start;
    sd->name_len = name.len;
    sd->line = kw.line;
    sd->col = kw.col;

    size_t cap = 0;
    while (!check(p, TOK_RBRACE) && !check(p, TOK_EOF) && !p->err->has_error) {
        Token fname = expect(p, TOK_IDENT, "field name");
        expect(p, TOK_COLON, "':'");
        TypeRef *fty = parse_type(p);
        match(p, TOK_COMMA);
        match(p, TOK_SEMI);
        if (sd->field_count == cap) {
            cap = cap ? cap * 2 : 4;
            sd->fields = xrealloc(sd->fields, cap * sizeof(Field));
        }
        sd->fields[sd->field_count].name = fname.start;
        sd->fields[sd->field_count].name_len = fname.len;
        sd->fields[sd->field_count].type = fty;
        sd->fields[sd->field_count].line = fname.line;
        sd->fields[sd->field_count].col = fname.col;
        sd->field_count++;
    }
    expect(p, TOK_RBRACE, "'}'");
    return sd;
}

static FnDecl *parse_fn(Parser *p) {
    Token kw = expect(p, TOK_FN, "'fn'");
    Token name = expect(p, TOK_IDENT, "function name");
    expect(p, TOK_LPAREN, "'('");
    FnDecl *fn = xcalloc(1, sizeof(FnDecl));
    fn->name = name.start;
    fn->name_len = name.len;
    fn->line = kw.line;
    fn->col = kw.col;

    size_t cap = 0;
    if (!check(p, TOK_RPAREN)) {
        for (;;) {
            BorrowKind param_borrow = BORROW_NONE;
            if (match(p, TOK_VIEW))      param_borrow = BORROW_VIEW;
            else if (match(p, TOK_MUT))  param_borrow = BORROW_MUT;

            Token pname = expect(p, TOK_IDENT, "parameter name");
            expect(p, TOK_COLON, "':'");
            TypeRef *pty = parse_type(p);
            if (pty && param_borrow != BORROW_NONE) {
                if (pty->borrow != BORROW_NONE) {
                    fail_at(p, pname.line, pname.col,
                            "duplicate borrow modifier on parameter '%.*s'",
                            (int)pname.len, pname.start);
                }
                pty->borrow = param_borrow;
            }
            if (fn->param_count == cap) {
                cap = cap ? cap * 2 : 4;
                fn->params = xrealloc(fn->params, cap * sizeof(Param));
            }
            fn->params[fn->param_count].name = pname.start;
            fn->params[fn->param_count].name_len = pname.len;
            fn->params[fn->param_count].type = pty;
            fn->params[fn->param_count].is_gen = false;
            fn->params[fn->param_count].is_gen_slot = false;
            fn->params[fn->param_count].line = pname.line;
            fn->params[fn->param_count].col = pname.col;
            fn->param_count++;
            if (!match(p, TOK_COMMA)) break;
        }
    }
    expect(p, TOK_RPAREN, "')'");

    if (match(p, TOK_ARROW)) {
        fn->ret_type = parse_type(p);
        if (fn->ret_type && match(p, TOK_BANG)) {
            fn->ret_type->can_fail = true;
        }
    } else {
        fn->ret_type = new_type(TY_VOID);
    }

    fn->body = parse_block(p);
    return fn;
}

Program *parse_program(const char *src, size_t len, ParseError *err) {
    memset(err, 0, sizeof(*err));
    Parser p;
    memset(&p, 0, sizeof(p));
    lexer_init(&p.lex, src, len);
    p.err = err;
    p.struct_lit_allowed = true;
    p.cur = lexer_next(&p.lex);
    p.next = lexer_next(&p.lex);
    check_comment_closed(&p);

    Program *prog = xcalloc(1, sizeof(Program));
    size_t scap = 0;
    size_t fcap = 0;

    while (!check(&p, TOK_EOF) && !err->has_error) {
        if (check(&p, TOK_STRUCT)) {
            StructDecl *sd = parse_struct(&p);
            if (prog->struct_count == scap) {
                scap = scap ? scap * 2 : 4;
                prog->structs = xrealloc(prog->structs, scap * sizeof(StructDecl *));
            }
            prog->structs[prog->struct_count++] = sd;
        } else if (check(&p, TOK_FN)) {
            FnDecl *fn = parse_fn(&p);
            if (prog->fn_count == fcap) {
                fcap = fcap ? fcap * 2 : 8;
                prog->fns = xrealloc(prog->fns, fcap * sizeof(FnDecl *));
            }
            prog->fns[prog->fn_count++] = fn;
        } else {
            fail_at(&p, p.cur.line, p.cur.col,
                    "expected top-level 'fn' or 'struct', got %s",
                    token_kind_name(p.cur.kind));
            break;
        }
    }

    if (err->has_error) {
        free_program(prog);
        return NULL;
    }
    return prog;
}

static void free_type(TypeRef *t) {
    if (!t) return;
    free_type(t->elem);
    free_type(t->key);
    free(t);
}

static void free_expr(Expr *e) {
    if (!e) return;
    switch (e->kind) {
        case EXPR_BORROW:
            free_expr(e->as.borrow.target);
            break;
        case EXPR_UNARY:
            free_expr(e->as.unary.operand);
            break;
        case EXPR_BINARY:
            free_expr(e->as.binary.left);
            free_expr(e->as.binary.right);
            break;
        case EXPR_CALL:
            free_expr(e->as.call.callee);
            for (size_t i = 0; i < e->as.call.arg_count; i++) {
                free_expr(e->as.call.args[i]);
            }
            free(e->as.call.args);
            break;
        case EXPR_FIELD:
            free_expr(e->as.field.object);
            break;
        case EXPR_INDEX:
            free_expr(e->as.index.object);
            free_expr(e->as.index.index);
            break;
        case EXPR_STRUCT_LIT:
            for (size_t i = 0; i < e->as.struct_lit.init_count; i++) {
                free_expr(e->as.struct_lit.inits[i].value);
            }
            free(e->as.struct_lit.inits);
            break;
        case EXPR_PIPE_NEW:
            free_type(e->as.pipe_new.elem_type);
            free_expr(e->as.pipe_new.capacity);
            break;
        case EXPR_LIST_NEW:
            free_type(e->as.list_new.elem_type);
            free_expr(e->as.list_new.capacity);
            break;
        case EXPR_MAP_NEW:
            free_type(e->as.map_new.key_type);
            free_type(e->as.map_new.val_type);
            break;
        default:
            break;
    }
    free_type(e->resolved_type);
    free(e);
}

static void free_block(Block *b);

static void free_stmt(Stmt *s) {
    if (!s) return;
    switch (s->kind) {
        case STMT_LET:
        case STMT_VAR:
            free_type(s->as.var_decl.type);
            free_expr(s->as.var_decl.init);
            free_block(s->as.var_decl.err_block);
            break;
        case STMT_ASSIGN:
            free_expr(s->as.assign.target);
            free_expr(s->as.assign.value);
            break;
        case STMT_EXPR:
            free_expr(s->as.expr.expr);
            break;
        case STMT_RETURN:
            free_expr(s->as.ret.value);
            break;
        case STMT_IF:
            free_expr(s->as.if_stmt.cond);
            free_block(s->as.if_stmt.then_block);
            free_block(s->as.if_stmt.else_block);
            break;
        case STMT_WHILE:
            free_expr(s->as.while_stmt.cond);
            free_block(s->as.while_stmt.body);
            break;
        case STMT_DEFER:
            free_expr(s->as.defer_stmt.call);
            break;
        case STMT_SPAWN:
            free_expr(s->as.spawn_stmt.call);
            break;
        case STMT_BLOCK:
            free_block(s->as.block_stmt.block);
            break;
        case STMT_BREAK:
        case STMT_CONTINUE:
            break;
    }
    free(s);
}

static void free_block(Block *b) {
    if (!b) return;
    for (size_t i = 0; i < b->count; i++) {
        free_stmt(b->stmts[i]);
    }
    free(b->stmts);
    free(b);
}

void free_program(Program *prog) {
    if (!prog) return;
    for (size_t i = 0; i < prog->struct_count; i++) {
        StructDecl *sd = prog->structs[i];
        for (size_t j = 0; j < sd->field_count; j++) {
            free_type(sd->fields[j].type);
        }
        free(sd->fields);
        free(sd);
    }
    free(prog->structs);
    for (size_t i = 0; i < prog->fn_count; i++) {
        FnDecl *fn = prog->fns[i];
        for (size_t j = 0; j < fn->param_count; j++) {
            free_type(fn->params[j].type);
        }
        free(fn->params);
        free_type(fn->ret_type);
        free_block(fn->body);
        free(fn);
    }
    free(prog->fns);
    for (size_t i = 0; i < prog->file_count; i++) free(prog->files[i]);
    free(prog->files);
    free(prog);
}
