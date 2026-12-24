/* REPL that, for now, prints the tokens of each input line. */

#include "lexer.h"
#include "lineedit.h"

#include <locale.h>
#include <stdio.h>
#include <stdlib.h>

static const char *token_name(scheme_token_type type)
{
    switch (type) {
    case SCHEME_TOKEN_LPAREN:            return "LPAREN";
    case SCHEME_TOKEN_RPAREN:            return "RPAREN";
    case SCHEME_TOKEN_VECTOR_START:      return "VECTOR_START";
    case SCHEME_TOKEN_BYTEVECTOR_START:  return "BYTEVECTOR_START";
    case SCHEME_TOKEN_QUOTE:             return "QUOTE";
    case SCHEME_TOKEN_QUASIQUOTE:        return "QUASIQUOTE";
    case SCHEME_TOKEN_UNQUOTE:           return "UNQUOTE";
    case SCHEME_TOKEN_UNQUOTE_SPLICING:  return "UNQUOTE_SPLICING";
    case SCHEME_TOKEN_DOT:               return "DOT";
    case SCHEME_TOKEN_DATUM_COMMENT:     return "DATUM_COMMENT";
    case SCHEME_TOKEN_LABEL_DEF:         return "LABEL_DEF";
    case SCHEME_TOKEN_LABEL_REF:         return "LABEL_REF";
    case SCHEME_TOKEN_BOOLEAN:           return "BOOLEAN";
    case SCHEME_TOKEN_CHARACTER:         return "CHARACTER";
    case SCHEME_TOKEN_NUMBER:            return "NUMBER";
    case SCHEME_TOKEN_STRING:            return "STRING";
    case SCHEME_TOKEN_IDENTIFIER:        return "IDENTIFIER";
    case SCHEME_TOKEN_INCOMPLETE:        return "INCOMPLETE";
    case SCHEME_TOKEN_EOF:               return "EOF";
    case SCHEME_TOKEN_ERROR:             return "ERROR";
    }
    return "?";
}

static const char *error_name(scheme_lexer_error error)
{
    switch (error) {
    case SCHEME_LEXER_ERROR_INVALID_UTF8:
        return "invalid UTF-8";
    case SCHEME_LEXER_ERROR_RESERVED_CHAR:
        return "reserved character";
    case SCHEME_LEXER_ERROR_INVALID_TOKEN:
        return "invalid token";
    case SCHEME_LEXER_ERROR_INVALID_HASH_SYNTAX:
        return "invalid # syntax";
    case SCHEME_LEXER_ERROR_INVALID_DIRECTIVE:
        return "invalid directive";
    case SCHEME_LEXER_ERROR_INVALID_CHARACTER:
        return "invalid character name";
    case SCHEME_LEXER_ERROR_INVALID_ESCAPE:
        return "invalid escape";
    case SCHEME_LEXER_ERROR_INVALID_LABEL:
        return "invalid label";
    case SCHEME_LEXER_ERROR_UNTERMINATED_STRING:
        return "unterminated string";
    case SCHEME_LEXER_ERROR_UNTERMINATED_IDENTIFIER:
        return "unterminated identifier";
    case SCHEME_LEXER_ERROR_UNTERMINATED_COMMENT:
        return "unterminated comment";
    case SCHEME_LEXER_ERROR_OUT_OF_MEMORY:
        return "out of memory";
    }
    return "?";
}

static void print_token(const scheme_lexer *lx, const scheme_token *tok)
{
    printf("%zu:%zu %s", tok->start.line, tok->start.column,
           token_name(tok->type));

    switch (tok->type) {
    case SCHEME_TOKEN_NUMBER:
    case SCHEME_TOKEN_STRING:
    case SCHEME_TOKEN_IDENTIFIER: {
        char *text = malloc(tok->text_len + 1);
        if (text == NULL)
            break;
        scheme_lexer_text(lx, tok, (uint8_t *)text);
        printf(" \"%.*s\"", (int)tok->text_len, text);
        free(text);
        break;
    }
    case SCHEME_TOKEN_BOOLEAN:
        printf(" %s", tok->value.boolean ? "#t" : "#f");
        break;
    case SCHEME_TOKEN_CHARACTER:
        printf(" U+%04X", (unsigned)tok->value.character);
        break;
    case SCHEME_TOKEN_LABEL_DEF:
    case SCHEME_TOKEN_LABEL_REF:
        printf(" %zu", tok->value.label);
        break;
    case SCHEME_TOKEN_ERROR:
        printf(" %s", error_name(tok->value.error));
        break;
    default:
        break;
    }
    putchar('\n');
}

/* Prints tokens until the lexer needs more input or reaches the end. */
static void print_tokens(scheme_lexer *lx)
{
    for (;;) {
        scheme_token tok = scheme_lexer_next(lx);
        if (tok.type == SCHEME_TOKEN_INCOMPLETE)
            break;
        print_token(lx, &tok);
        if (tok.type == SCHEME_TOKEN_EOF)
            break;
    }
    scheme_lexer_clear_text(lx);
}

int main(void)
{
    setlocale(LC_CTYPE, "");

    scheme_lexer *lx = scheme_lexer_new();
    if (lx == NULL) {
        fputs("out of memory\n", stderr);
        return EXIT_FAILURE;
    }

    for (;;) {
        const char *prompt =
            scheme_lexer_has_pending_input(lx) ? "... " : "> ";
        size_t len;
        char *line = lineedit_read(prompt, &len);
        if (line == NULL)
            break;
        if (len > 0)
            lineedit_add_history(line);

        bool ok = scheme_lexer_feed(lx, (const uint8_t *)line, len)
                  && scheme_lexer_feed(lx, (const uint8_t *)"\n", 1);
        free(line);
        if (!ok) {
            fputs("out of memory\n", stderr);
            break;
        }
        print_tokens(lx);
    }

    putchar('\n');
    scheme_lexer_finish(lx);
    print_tokens(lx);
    scheme_lexer_free(lx);
    return EXIT_SUCCESS;
}
