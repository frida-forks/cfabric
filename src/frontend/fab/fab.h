#ifndef FAB_H
#define FAB_H

#include "cfabric_ir.h"

typedef enum {
    FAB_EOF = 0,
    FAB_NEWLINE,
    FAB_INDENT,
    FAB_DEDENT,
    FAB_IDENT,
    FAB_INT,
    FAB_FLOAT,
    FAB_STR,
    FAB_LPAREN,
    FAB_RPAREN,
    FAB_LBRACK,
    FAB_RBRACK,
    FAB_COMMA,
    FAB_COLON,
    FAB_DOTDOT,   /* .. */
    FAB_DOTDOTEQ, /* ..= */
    FAB_ARROW,    /* -> */
    FAB_COLONEQ,  /* := */
    FAB_PIPE,     /* | */
    FAB_PLUS,
    FAB_PLUSPLUS,
    FAB_PLUSEQ,
    FAB_MINUS,
    FAB_MINUSMINUS,
    FAB_MINUSEQ,
    FAB_STAR,
    FAB_STAREQ,
    FAB_SLASH,
    FAB_SLASHEQ,
    FAB_PERCENT,
    FAB_EQ,       /* = */
    FAB_EQEQ,     /* == */
    FAB_NEQ,      /* != */
    FAB_LT,
    FAB_LE,
    FAB_GT,
    FAB_GE,
    FAB_BANG,     /* ! */
    FAB_DOT,      /* . */
    FAB_QMARK,    /* ? */
    FAB_QMARKQMARK, /* ?? */
    FAB_ELLIPSIS, /* ... */
} FabTokKind;

typedef struct {
    FabTokKind kind;
    uint32_t   line;
    const char *ptr;
    uint32_t   len;
    int64_t    ival;
    double     fval;
} FabTok;

void fab_lex(const char *src, FabTok **out_toks, uint32_t *out_count);
void fab_compile_pipeline(const char *src);

#endif
