#include "lexer.h"

#include <ctype.h>
#include <stdbool.h>
#include <string.h>

void lexer_init(Lexer *l, const char *src, size_t len) {
    l->src = src;
    l->len = len;
    l->pos = 0;
    l->line = 1;
    l->col = 1;
    l->comment_open = false;
}

static char peek(const Lexer *l, size_t offset) {
    size_t idx = l->pos + offset;
    if (idx >= l->len) return '\0';
    return l->src[idx];
}

static char advance(Lexer *l) {
    if (l->pos >= l->len) return '\0';
    char c = l->src[l->pos++];
    if (c == '\n') {
        l->line++;
        l->col = 1;
    } else {
        l->col++;
    }
    return c;
}

static void skip_ws_and_comments(Lexer *l) {
    for (;;) {
        char c = peek(l, 0);
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
            advance(l);
            continue;
        }
        if (c == '/' && peek(l, 1) == '/') {
            while (peek(l, 0) != '\0' && peek(l, 0) != '\n') {
                advance(l);
            }
            continue;
        }
        if (c == '/' && peek(l, 1) == '*') {
            size_t start = l->pos;
            int line = l->line;
            int col = l->col;
            advance(l);
            advance(l);
            bool closed = false;
            while (peek(l, 0) != '\0') {
                if (peek(l, 0) == '*' && peek(l, 1) == '/') {
                    advance(l);
                    advance(l);
                    closed = true;
                    break;
                }
                advance(l);
            }
            if (!closed) {
                /* Point at the opening '/' so the error names it. */
                l->pos = start;
                l->line = line;
                l->col = col;
                l->comment_open = true;
                return;
            }
            continue;
        }
        break;
    }
}

static Token make_tok(TokenKind kind, const char *start, size_t len, int line, int col) {
    Token t;
    t.kind = kind;
    t.start = start;
    t.len = len;
    t.line = line;
    t.col = col;
    return t;
}

static TokenKind keyword_kind(const char *s, size_t len) {
    struct Kw {
        const char *name;
        TokenKind kind;
    };
    static const struct Kw kws[] = {
        {"fn",     TOK_FN},
        {"struct", TOK_STRUCT},
        {"let",    TOK_LET},
        {"var",    TOK_VAR},
        {"return", TOK_RETURN},
        {"if",     TOK_IF},
        {"else",   TOK_ELSE},
        {"while",    TOK_WHILE},
        {"for",      TOK_FOR},
        {"break",    TOK_BREAK},
        {"continue", TOK_CONTINUE},
        {"defer",    TOK_DEFER},
        {"spawn",  TOK_SPAWN},
        {"read",   TOK_VIEW},
        {"write",  TOK_MUT},
        {"true",   TOK_TRUE},
        {"false",  TOK_FALSE},
        {"pipe",   TOK_PIPE},
        {"arena",  TOK_ARENA},
        {"file",   TOK_FILE},
        {"sock",   TOK_SOCK},
        {"map",    TOK_MAP},
        {"int",    TOK_TY_INT},
        {"bool",   TOK_TY_BOOL},
        {"str",    TOK_TY_STR},
        {"void",   TOK_TY_VOID},
    };
    for (size_t i = 0; i < sizeof(kws) / sizeof(kws[0]); i++) {
        if (strlen(kws[i].name) == len && memcmp(s, kws[i].name, len) == 0) {
            return kws[i].kind;
        }
    }
    return TOK_IDENT;
}

static bool is_ident_start(char c) {
    return isalpha((unsigned char)c) || c == '_';
}

static bool is_ident_cont(char c) {
    return isalnum((unsigned char)c) || c == '_';
}

/* Texts inside '${ }' inside texts, this deep at most. */
#define BERU_MAX_TEXT_NESTING 256

static bool skip_text_value(Lexer *l, int nesting);

/* Reads a text after its opening quote, up to and including the closing one.
 * False if the line or the file ends first. */
static bool skip_text(Lexer *l, int nesting) {
    for (;;) {
        char c = peek(l, 0);
        if (c == '\0' || c == '\n') return false;
        advance(l);
        if (c == '"') return true;
        if (c == '\\') {
            if (peek(l, 0) == '\0' || peek(l, 0) == '\n') return false;
            advance(l);
        } else if (c == '$' && peek(l, 0) == '{') {
            advance(l);
            if (!skip_text_value(l, nesting + 1)) return false;
        }
    }
}

/* Reads the code of a '${ }' up to and including its '}'. A '"' in it starts
 * a text of its own, so "${f("}")}" is one text. */
static bool skip_text_value(Lexer *l, int nesting) {
    if (nesting > BERU_MAX_TEXT_NESTING) return false;
    int depth = 1;
    for (;;) {
        char c = peek(l, 0);
        if (c == '\0' || c == '\n') return false;
        advance(l);
        if (c == '"' && !skip_text(l, nesting)) return false;
        if (c == '{') depth++;
        if (c == '}' && --depth == 0) return true;
    }
}

Token lexer_next(Lexer *l) {
    skip_ws_and_comments(l);

    int line = l->line;
    int col = l->col;
    const char *start = l->src + l->pos;

    if (l->comment_open) {
        return make_tok(TOK_ERR, start, 2, line, col);
    }

    if (l->pos >= l->len) {
        return make_tok(TOK_EOF, start, 0, line, col);
    }

    char c = advance(l);

    if (is_ident_start(c)) {
        while (is_ident_cont(peek(l, 0))) advance(l);
        size_t len = (size_t)((l->src + l->pos) - start);
        return make_tok(keyword_kind(start, len), start, len, line, col);
    }

    if (isdigit((unsigned char)c)) {
        while (isdigit((unsigned char)peek(l, 0))) advance(l);
        size_t len = (size_t)((l->src + l->pos) - start);
        return make_tok(TOK_INT, start, len, line, col);
    }

    if (c == '"') {
        bool closed = skip_text(l, 0);
        size_t len = (size_t)((l->src + l->pos) - start);
        return make_tok(closed ? TOK_STRING : TOK_ERR, start, len, line, col);
    }

    switch (c) {
        case '(': return make_tok(TOK_LPAREN, start, 1, line, col);
        case ')': return make_tok(TOK_RPAREN, start, 1, line, col);
        case '{': return make_tok(TOK_LBRACE, start, 1, line, col);
        case '}': return make_tok(TOK_RBRACE, start, 1, line, col);
        case '[': return make_tok(TOK_LBRACKET, start, 1, line, col);
        case ']': return make_tok(TOK_RBRACKET, start, 1, line, col);
        case ',': return make_tok(TOK_COMMA, start, 1, line, col);
        case ':': return make_tok(TOK_COLON, start, 1, line, col);
        case ';': return make_tok(TOK_SEMI, start, 1, line, col);
        case '.': return make_tok(TOK_DOT, start, 1, line, col);
        case '+': return make_tok(TOK_PLUS, start, 1, line, col);
        case '*': return make_tok(TOK_STAR, start, 1, line, col);
        case '/': return make_tok(TOK_SLASH, start, 1, line, col);
        case '%': return make_tok(TOK_PERCENT, start, 1, line, col);
        case '-':
            if (peek(l, 0) == '>') {
                advance(l);
                return make_tok(TOK_ARROW, start, 2, line, col);
            }
            return make_tok(TOK_MINUS, start, 1, line, col);
        case '=':
            if (peek(l, 0) == '=') {
                advance(l);
                return make_tok(TOK_EQ, start, 2, line, col);
            }
            return make_tok(TOK_ASSIGN, start, 1, line, col);
        case '!':
            if (peek(l, 0) == '=') {
                advance(l);
                return make_tok(TOK_NE, start, 2, line, col);
            }
            return make_tok(TOK_BANG, start, 1, line, col);
        case '<':
            if (peek(l, 0) == '=') {
                advance(l);
                return make_tok(TOK_LE, start, 2, line, col);
            }
            return make_tok(TOK_LT, start, 1, line, col);
        case '>':
            if (peek(l, 0) == '=') {
                advance(l);
                return make_tok(TOK_GE, start, 2, line, col);
            }
            return make_tok(TOK_GT, start, 1, line, col);
        case '&':
            if (peek(l, 0) == '&') {
                advance(l);
                return make_tok(TOK_AND, start, 2, line, col);
            }
            break;
        case '|':
            if (peek(l, 0) == '|') {
                advance(l);
                return make_tok(TOK_OR, start, 2, line, col);
            }
            break;
        default:
            break;
    }

    return make_tok(TOK_ERR, start, 1, line, col);
}

const char *token_kind_name(TokenKind k) {
    switch (k) {
        case TOK_EOF:     return "EOF";
        case TOK_ERR:     return "invalid token";
        case TOK_IDENT:   return "identifier";
        case TOK_INT:     return "integer";
        case TOK_STRING:  return "string";
        case TOK_FN:      return "'fn'";
        case TOK_STRUCT:  return "'struct'";
        case TOK_LET:     return "'let'";
        case TOK_VAR:     return "'var'";
        case TOK_RETURN:  return "'return'";
        case TOK_IF:      return "'if'";
        case TOK_ELSE:    return "'else'";
        case TOK_WHILE:    return "'while'";
        case TOK_FOR:      return "'for'";
        case TOK_BREAK:    return "'break'";
        case TOK_CONTINUE: return "'continue'";
        case TOK_DEFER:    return "'defer'";
        case TOK_SPAWN:   return "'spawn'";
        case TOK_VIEW:    return "'read'";
        case TOK_MUT:     return "'write'";
        case TOK_TRUE:    return "'true'";
        case TOK_FALSE:   return "'false'";
        case TOK_PIPE:    return "'pipe'";
        case TOK_ARENA:   return "'arena'";
        case TOK_FILE:    return "'file'";
        case TOK_SOCK:    return "'sock'";
        case TOK_MAP:     return "'map'";
        case TOK_TY_INT:  return "'int'";
        case TOK_TY_BOOL: return "'bool'";
        case TOK_TY_STR:  return "'str'";
        case TOK_TY_VOID: return "'void'";
        case TOK_LPAREN:  return "'('";
        case TOK_RPAREN:  return "')'";
        case TOK_LBRACE:   return "'{'";
        case TOK_RBRACE:   return "'}'";
        case TOK_LBRACKET: return "'['";
        case TOK_RBRACKET: return "']'";
        case TOK_COMMA:    return "','";
        case TOK_COLON:   return "':'";
        case TOK_SEMI:    return "';'";
        case TOK_DOT:     return "'.'";
        case TOK_ARROW:   return "'->'";
        case TOK_ASSIGN:  return "'='";
        case TOK_PLUS:    return "'+'";
        case TOK_MINUS:   return "'-'";
        case TOK_STAR:    return "'*'";
        case TOK_SLASH:   return "'/'";
        case TOK_PERCENT: return "'%'";
        case TOK_EQ:      return "'=='";
        case TOK_NE:      return "'!='";
        case TOK_LT:      return "'<'";
        case TOK_LE:      return "'<='";
        case TOK_GT:      return "'>'";
        case TOK_GE:      return "'>='";
        case TOK_AND:     return "'&&'";
        case TOK_OR:      return "'||'";
        case TOK_BANG:    return "'!'";
    }
    return "unknown";
}
