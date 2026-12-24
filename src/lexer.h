/*
 * Lexer for the lexical syntax of R7RS.
 *
 * Input is fed in chunks of UTF-8. scheme_lexer_next() returns
 * SCHEME_TOKEN_INCOMPLETE when a token may continue beyond the input fed so
 * far; the token is then read again from its start once more input arrives.
 * scheme_lexer_finish() marks the end of input.
 *
 * Token text is kept in a buffer owned by the lexer and stays valid until
 * scheme_lexer_clear_text() or scheme_lexer_free() is called.
 */

#ifndef SCHEME_LEXER_H
#define SCHEME_LEXER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "unicode.h"

typedef struct scheme_lexer scheme_lexer;

typedef enum {
    SCHEME_TOKEN_LPAREN,            /* ( */
    SCHEME_TOKEN_RPAREN,            /* ) */
    SCHEME_TOKEN_VECTOR_START,      /* #( */
    SCHEME_TOKEN_BYTEVECTOR_START,  /* #u8( */
    SCHEME_TOKEN_QUOTE,             /* ' */
    SCHEME_TOKEN_QUASIQUOTE,        /* ` */
    SCHEME_TOKEN_UNQUOTE,           /* , */
    SCHEME_TOKEN_UNQUOTE_SPLICING,  /* ,@ */
    SCHEME_TOKEN_DOT,               /* . */
    SCHEME_TOKEN_DATUM_COMMENT,     /* #; */
    SCHEME_TOKEN_LABEL_DEF,         /* #n= */
    SCHEME_TOKEN_LABEL_REF,         /* #n# */
    SCHEME_TOKEN_BOOLEAN,
    SCHEME_TOKEN_CHARACTER,
    SCHEME_TOKEN_NUMBER,
    SCHEME_TOKEN_STRING,
    SCHEME_TOKEN_IDENTIFIER,
    SCHEME_TOKEN_INCOMPLETE,
    SCHEME_TOKEN_EOF,
    SCHEME_TOKEN_ERROR
} scheme_token_type;

typedef enum {
    SCHEME_LEXER_ERROR_INVALID_UTF8,
    SCHEME_LEXER_ERROR_RESERVED_CHAR,       /* [ ] { } */
    SCHEME_LEXER_ERROR_INVALID_TOKEN,       /* neither number nor identifier */
    SCHEME_LEXER_ERROR_INVALID_HASH_SYNTAX, /* e.g. #z */
    SCHEME_LEXER_ERROR_INVALID_DIRECTIVE,   /* #! other than (no-)fold-case */
    SCHEME_LEXER_ERROR_INVALID_CHARACTER,   /* e.g. #\nonsense */
    SCHEME_LEXER_ERROR_INVALID_ESCAPE,
    SCHEME_LEXER_ERROR_INVALID_LABEL,       /* number too large */
    SCHEME_LEXER_ERROR_UNTERMINATED_STRING,
    SCHEME_LEXER_ERROR_UNTERMINATED_IDENTIFIER,
    SCHEME_LEXER_ERROR_UNTERMINATED_COMMENT,
    SCHEME_LEXER_ERROR_OUT_OF_MEMORY
} scheme_lexer_error;

/** Position in the input; line and column count from 1, columns in code
 *  points. */
typedef struct {
    size_t line;
    size_t column;
} scheme_lexer_position;

typedef struct {
    scheme_token_type type;
    scheme_lexer_position start;

    /** Text of numbers, strings and identifiers, read with
     *  scheme_lexer_text(). Escapes are resolved; numbers keep their
     *  spelling. */
    size_t text_offset;
    size_t text_len;

    union {
        bool boolean;                 /**< SCHEME_TOKEN_BOOLEAN */
        unicode_codepoint character;  /**< SCHEME_TOKEN_CHARACTER */
        size_t label;                 /**< SCHEME_TOKEN_LABEL_DEF/_REF */
        scheme_lexer_error error;     /**< SCHEME_TOKEN_ERROR */
    } value;
} scheme_token;

/** A short English description of the error. */
const char *scheme_lexer_error_message(scheme_lexer_error error);

/** Creates a lexer without input. Returns NULL on allocation failure. */
scheme_lexer *scheme_lexer_new(void);

/** Releases the lexer and its buffers. Accepts NULL. */
void scheme_lexer_free(scheme_lexer *lx);

/**
 * Appends a chunk of input. The data is copied.
 *
 * Must not be called after scheme_lexer_finish(). A UTF-8 sequence may be
 * split across chunks. An incomplete token is rescanned from its start
 * after each chunk, so feed large chunks where possible.
 *
 * @return false on allocation failure; the lexer is then unchanged.
 */
bool scheme_lexer_feed(scheme_lexer *lx, const uint8_t *data, size_t len);

/** Marks the end of input. */
void scheme_lexer_finish(scheme_lexer *lx);

/**
 * Returns the next token.
 *
 * After SCHEME_TOKEN_ERROR, lexing resumes behind the faulty token. After
 * SCHEME_TOKEN_EOF, every call returns SCHEME_TOKEN_EOF again.
 */
scheme_token scheme_lexer_next(scheme_lexer *lx);

/**
 * Checks whether input has been fed that no returned token covers yet,
 * such as the beginning of an unterminated comment.
 */
bool scheme_lexer_has_pending_input(const scheme_lexer *lx);

/** Copies the text of @p tok (text_len bytes) to @p dst. */
void scheme_lexer_text(const scheme_lexer *lx, const scheme_token *tok,
                       uint8_t *dst);

/** Discards the text of all tokens returned so far. */
void scheme_lexer_clear_text(scheme_lexer *lx);

/**
 * Discards all input and token text and continues at the given position as
 * if a CR had just been read when after_cr is set. A byte order mark is
 * skipped only if at_stream_start is set. #!fold-case stays in effect.
 */
void scheme_lexer_restart(scheme_lexer *lx, scheme_lexer_position position,
                          bool after_cr, bool at_stream_start);

/** Turns case folding on or off, as #!fold-case and #!no-fold-case do. */
void scheme_lexer_set_fold_case(scheme_lexer *lx, bool fold_case);

/**
 * Returns the input that no returned token covers yet. It stays valid until
 * the next call of scheme_lexer_feed() or scheme_lexer_restart().
 */
const uint8_t *scheme_lexer_pending_input(const scheme_lexer *lx,
                                          size_t *len);

/** Whether the UTF-8 text reads as an identifier without vertical lines. */
bool scheme_lexer_is_identifier_utf8(const uint8_t *s, size_t len);

#endif
