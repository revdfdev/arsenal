#ifndef ARSENAL_LEXER_H
#define ARSENAL_LEXER_H

#include <stdbool.h>
#include <stddef.h>

typedef enum TokenKind {
    TOK_EOF = 0,
    TOK_ERR,

    TOK_IDENT,
    TOK_INT,
    TOK_STRING,

    /* Keywords */
    TOK_FN,
    TOK_STRUCT,
    TOK_LET,
    TOK_VAR,
    TOK_RETURN,
    TOK_IF,
    TOK_ELSE,
    TOK_WHILE,
    TOK_FOR,
    TOK_BREAK,
    TOK_CONTINUE,
    TOK_DEFER,
    TOK_SPAWN,
    TOK_VIEW,
    TOK_MUT,
    TOK_TRUE,
    TOK_FALSE,
    TOK_PIPE,
    TOK_ARENA,
    TOK_FILE,
    TOK_SOCK,
    TOK_MAP,
    TOK_TY_INT,
    TOK_TY_BOOL,
    TOK_TY_STR,
    TOK_TY_VOID,

    /* Punctuation */
    TOK_LPAREN,
    TOK_RPAREN,
    TOK_LBRACE,
    TOK_RBRACE,
    TOK_LBRACKET,
    TOK_RBRACKET,
    TOK_COMMA,
    TOK_COLON,
    TOK_SEMI,
    TOK_DOT,
    TOK_ARROW,   /* -> */

    /* Operators */
    TOK_ASSIGN,  /* = */
    TOK_PLUS,
    TOK_MINUS,
    TOK_STAR,
    TOK_SLASH,
    TOK_PERCENT,
    TOK_EQ,      /* == */
    TOK_NE,      /* != */
    TOK_LT,
    TOK_LE,
    TOK_GT,
    TOK_GE,
    TOK_AND,     /* && */
    TOK_OR,      /* || */
    TOK_BANG     /* ! */
} TokenKind;

typedef struct Token {
    TokenKind kind;
    const char *start;
    size_t len;
    int line;
    int col;
} Token;

typedef struct Lexer {
    const char *src;
    size_t len;
    size_t pos;
    int line;
    int col;
    bool comment_open;  /* a block comment reached the end of the file */
} Lexer;

void lexer_init(Lexer *l, const char *src, size_t len);
Token lexer_next(Lexer *l);
const char *token_kind_name(TokenKind k);

#endif /* ARSENAL_LEXER_H */
