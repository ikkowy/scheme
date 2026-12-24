#include "lexer.h"

#include "chainbuf.h"

#include <assert.h>
#include <stdlib.h>
#include <string.h>

/* Everything needed to rewind to the start of a token. */
typedef struct {
    size_t pos;
    scheme_lexer_position position;
    bool after_cr;
} cursor;

struct scheme_lexer {
    uint8_t *input;
    size_t input_len;
    size_t input_cap;
    cursor cur;
    chainbuf *text;
    bool at_stream_start;
    bool finished;
    bool fold_case;
};

typedef enum {
    READ_OK,
    READ_END,       /* no complete character available (yet) */
    READ_INVALID
} read_status;

/* Outcome of lexing one piece of input. */
typedef enum {
    STEP_TOKEN,     /* a token, error or EOF was produced */
    STEP_SKIPPED,   /* whitespace, a comment or a directive was consumed */
    STEP_MORE       /* more input is needed */
} step;

/* Collects the first error found while a token is read to its end. */
typedef struct {
    bool failed;
    scheme_lexer_error error;
} error_state;

static const uint8_t BOM[] = { 0xEF, 0xBB, 0xBF };

static const struct {
    const char *name;
    unicode_codepoint value;
} CHARACTER_NAMES[] = {
    { "alarm", 0x07 },  { "backspace", 0x08 }, { "delete", 0x7F },
    { "escape", 0x1B }, { "newline", 0x0A },   { "null", 0x00 },
    { "return", 0x0D }, { "space", 0x20 },     { "tab", 0x09 },
};

static scheme_token make_token(scheme_token_type type,
                               scheme_lexer_position start)
{
    scheme_token tok = { 0 };
    tok.type = type;
    tok.start = start;
    return tok;
}

static scheme_token make_error(scheme_lexer_error error,
                               scheme_lexer_position start)
{
    scheme_token tok = make_token(SCHEME_TOKEN_ERROR, start);
    tok.value.error = error;
    return tok;
}

static void note_error(error_state *e, scheme_lexer_error error)
{
    if (!e->failed) {
        e->failed = true;
        e->error = error;
    }
}

/* Appends text for the current token, noting allocation failure. */
static void append_text(scheme_lexer *lx, const uint8_t *data, size_t len,
                        error_state *e)
{
    if (!chainbuf_append(lx->text, data, len))
        note_error(e, SCHEME_LEXER_ERROR_OUT_OF_MEMORY);
}

static void append_codepoint(scheme_lexer *lx, unicode_codepoint cp,
                             error_state *e)
{
    uint8_t buf[4];
    int len = unicode_encode_utf8(cp, buf);
    assert(len > 0);
    append_text(lx, buf, (size_t)len, e);
}

/*
 * Turns the text appended since text_offset into a token of the given type,
 * or into an error token if an error was noted.
 */
static step text_token(scheme_lexer *lx, scheme_token_type type,
                       size_t text_offset, scheme_lexer_position start,
                       const error_state *e, scheme_token *tok)
{
    if (e->failed) {
        chainbuf_truncate(lx->text, text_offset);
        *tok = make_error(e->error, start);
        return STEP_TOKEN;
    }
    *tok = make_token(type, start);
    tok->text_offset = text_offset;
    tok->text_len = chainbuf_size(lx->text) - text_offset;
    return STEP_TOKEN;
}

static read_status peek_at(const scheme_lexer *lx, size_t pos,
                           unicode_codepoint *cp, int *len)
{
    size_t avail = lx->input_len - pos;
    if (avail == 0)
        return READ_END;
    int n = unicode_decode_utf8(lx->input + pos, avail, cp);
    if (n > 0) {
        *len = n;
        return READ_OK;
    }
    /* A truncated sequence at the very end of the input is invalid. */
    if (n == UNICODE_DECODE_INCOMPLETE && !lx->finished)
        return READ_END;
    return READ_INVALID;
}

static read_status peek(const scheme_lexer *lx, unicode_codepoint *cp,
                        int *len)
{
    return peek_at(lx, lx->cur.pos, cp, len);
}

/* CR, LF and CR LF each end one line. */
static void advance(scheme_lexer *lx, unicode_codepoint cp, int len)
{
    cursor *c = &lx->cur;
    c->pos += (size_t)len;
    if (cp == '\n' && c->after_cr) {
        c->after_cr = false;
        return;
    }
    c->after_cr = cp == '\r';
    if (cp == '\n' || cp == '\r') {
        c->position.line++;
        c->position.column = 1;
    } else {
        c->position.column++;
    }
}

/* An invalid byte counts as one column. */
static void skip_invalid_byte(scheme_lexer *lx)
{
    advance(lx, 0, 1);
}

static bool is_whitespace(unicode_codepoint cp)
{
    return cp == ' ' || cp == '\t' || cp == '\n' || cp == '\r'
           || cp == '\f';
}

static bool is_intraline_whitespace(unicode_codepoint cp)
{
    return cp == ' ' || cp == '\t';
}

static bool is_delimiter(unicode_codepoint cp)
{
    return is_whitespace(cp) || cp == '|' || cp == '(' || cp == ')'
           || cp == '"' || cp == ';';
}

static bool is_ascii_letter(unicode_codepoint cp)
{
    return (cp >= 'a' && cp <= 'z') || (cp >= 'A' && cp <= 'Z');
}

static bool is_digit(unicode_codepoint cp)
{
    return cp >= '0' && cp <= '9';
}

static int hex_value(unicode_codepoint cp)
{
    if (cp >= '0' && cp <= '9')
        return (int)(cp - '0');
    if (cp >= 'a' && cp <= 'f')
        return (int)(cp - 'a' + 10);
    if (cp >= 'A' && cp <= 'F')
        return (int)(cp - 'A' + 10);
    return -1;
}

static uint8_t ascii_lower(uint8_t c)
{
    return c >= 'A' && c <= 'Z' ? (uint8_t)(c - 'A' + 'a') : c;
}

static bool equals_ignoring_case(const uint8_t *s, size_t len,
                                 const char *word)
{
    size_t n = strlen(word);
    if (len != n)
        return false;
    for (size_t i = 0; i < n; i++) {
        if (ascii_lower(s[i]) != (uint8_t)word[i])
            return false;
    }
    return true;
}

/* Non-ASCII characters permitted in identifiers. */
static bool is_identifier_codepoint(unicode_codepoint cp)
{
    if (cp == 0x200C || cp == 0x200D)
        return true;
    switch (unicode_get_category(cp)) {
    case UNICODE_LU: case UNICODE_LL: case UNICODE_LT: case UNICODE_LM:
    case UNICODE_LO: case UNICODE_MN: case UNICODE_MC: case UNICODE_ME:
    case UNICODE_ND: case UNICODE_NL: case UNICODE_NO: case UNICODE_PD:
    case UNICODE_PC: case UNICODE_PO: case UNICODE_SC: case UNICODE_SM:
    case UNICODE_SK: case UNICODE_SO: case UNICODE_CO:
        return true;
    default:
        return false;
    }
}

static bool is_initial(unicode_codepoint cp)
{
    if (cp < 0x80)
        return is_ascii_letter(cp)
               || (cp != 0 && strchr("!$%&*/:<=>?@^_~", (int)cp) != NULL);
    if (!is_identifier_codepoint(cp))
        return false;
    unicode_category c = unicode_get_category(cp);
    return c != UNICODE_ND && c != UNICODE_MC && c != UNICODE_ME;
}

static bool is_subsequent(unicode_codepoint cp)
{
    if (cp < 0x80)
        return is_initial(cp) || is_digit(cp) || cp == '+' || cp == '-'
               || cp == '.' || cp == '@';
    return is_identifier_codepoint(cp);
}

static bool is_sign_subsequent(unicode_codepoint cp)
{
    return is_initial(cp) || cp == '+' || cp == '-' || cp == '@';
}

static bool is_dot_subsequent(unicode_codepoint cp)
{
    return is_sign_subsequent(cp) || cp == '.';
}

/* Decodes s, which must be well-formed UTF-8, into code points. */
typedef struct {
    const uint8_t *s;
    size_t len;
    size_t pos;
} utf8_iter;

static bool next_codepoint(utf8_iter *it, unicode_codepoint *cp)
{
    if (it->pos >= it->len)
        return false;
    int n = unicode_decode_utf8(it->s + it->pos, it->len - it->pos, cp);
    assert(n > 0);
    it->pos += (size_t)n;
    return true;
}

static bool rest_is_subsequent(utf8_iter *it)
{
    unicode_codepoint cp;
    while (next_codepoint(it, &cp)) {
        if (!is_subsequent(cp))
            return false;
    }
    return true;
}

/* An identifier not enclosed in vertical lines. */
static bool is_identifier(const uint8_t *s, size_t len)
{
    utf8_iter it = { s, len, 0 };
    unicode_codepoint first, second, third;
    if (!next_codepoint(&it, &first))
        return false;
    if (is_initial(first))
        return rest_is_subsequent(&it);

    if (first == '+' || first == '-') {
        if (!next_codepoint(&it, &second))
            return true;
        if (second == '.') {
            return next_codepoint(&it, &third) && is_dot_subsequent(third)
                   && rest_is_subsequent(&it);
        }
        return is_sign_subsequent(second) && rest_is_subsequent(&it);
    }

    if (first == '.') {
        return next_codepoint(&it, &second) && is_dot_subsequent(second)
               && rest_is_subsequent(&it);
    }
    return false;
}

typedef struct {
    const uint8_t *s;
    size_t len;
    int radix;
} number_text;

static bool at(const number_text *n, size_t i, char c)
{
    return i < n->len && ascii_lower(n->s[i]) == (uint8_t)c;
}

static bool is_radix_digit(const number_text *n, size_t i)
{
    if (i >= n->len)
        return false;
    int v = hex_value(n->s[i]);
    return v >= 0 && v < n->radix;
}

static size_t skip_digits(const number_text *n, size_t i)
{
    while (is_radix_digit(n, i))
        i++;
    return i;
}

static size_t skip_decimal_digits(const number_text *n, size_t i)
{
    while (i < n->len && is_digit(n->s[i]))
        i++;
    return i;
}

/* Matches <infnan> at i; returns the end, or 0 if there is none. */
static size_t match_infnan(const number_text *n, size_t i)
{
    static const char *const forms[] = { "inf.0", "nan.0" };
    if (!(at(n, i, '+') || at(n, i, '-')))
        return 0;
    for (size_t f = 0; f < 2; f++) {
        size_t j = 0;
        while (forms[f][j] != '\0' && at(n, i + 1 + j, forms[f][j]))
            j++;
        if (forms[f][j] == '\0')
            return i + 1 + j;
    }
    return 0;
}

/* Matches an optional exponent suffix at i; returns its end. */
static size_t match_suffix(const number_text *n, size_t i)
{
    if (!at(n, i, 'e'))
        return i;
    size_t j = i + 1;
    if (at(n, j, '+') || at(n, j, '-'))
        j++;
    size_t k = skip_decimal_digits(n, j);
    return k > j ? k : i;
}

/* Matches <ureal R> at i; returns the end, or 0 if there is none. */
static size_t match_ureal(const number_text *n, size_t i)
{
    size_t d = skip_digits(n, i);
    if (d > i) {
        if (at(n, d, '/')) {
            size_t e = skip_digits(n, d + 1);
            return e > d + 1 ? e : 0;
        }
        if (n->radix != 10)
            return d;
        if (at(n, d, '.'))
            d = skip_decimal_digits(n, d + 1);
        return match_suffix(n, d);
    }
    if (n->radix == 10 && at(n, i, '.') && i + 1 < n->len
        && is_digit(n->s[i + 1]))
        return match_suffix(n, skip_decimal_digits(n, i + 1));
    return 0;
}

/* Matches <real R> at i; returns the end, or 0 if there is none. */
static size_t match_real(const number_text *n, size_t i)
{
    size_t e = match_infnan(n, i);
    if (e > 0)
        return e;
    if (at(n, i, '+') || at(n, i, '-'))
        i++;
    return match_ureal(n, i);
}

/* Matches the imaginary part of <real> (+|-) ... i up to the end. */
static bool is_imaginary_tail(const number_text *n, size_t i)
{
    size_t e = match_infnan(n, i);
    if (e == 0) {
        e = match_ureal(n, i + 1);
        if (e == 0)
            e = i + 1;
    }
    return at(n, e, 'i') && e + 1 == n->len;
}

static bool is_complex(const number_text *n, size_t i)
{
    bool signed_start = at(n, i, '+') || at(n, i, '-');
    size_t e = match_real(n, i);
    if (e == 0)
        return signed_start && at(n, i + 1, 'i') && i + 2 == n->len;
    if (e == n->len)
        return true;
    if (at(n, e, '@')) {
        size_t f = match_real(n, e + 1);
        return f > 0 && f == n->len;
    }
    if (at(n, e, '+') || at(n, e, '-'))
        return is_imaginary_tail(n, e);
    return signed_start && at(n, e, 'i') && e + 1 == n->len;
}

static bool is_number(const uint8_t *s, size_t len)
{
    number_text n = { s, len, 10 };
    bool have_radix = false, have_exactness = false;
    size_t i = 0;

    while (at(&n, i, '#')) {
        uint8_t c = i + 1 < len ? ascii_lower(s[i + 1]) : 0;
        if (c == 'e' || c == 'i') {
            if (have_exactness)
                return false;
            have_exactness = true;
        } else if (c == 'b' || c == 'o' || c == 'd' || c == 'x') {
            if (have_radix)
                return false;
            have_radix = true;
            n.radix = c == 'b' ? 2 : c == 'o' ? 8 : c == 'd' ? 10 : 16;
        } else {
            return false;
        }
        i += 2;
    }
    return i < len && is_complex(&n, i);
}

/* Returns false while the input is still a prefix of the BOM. */
static bool skip_bom(scheme_lexer *lx)
{
    size_t avail = lx->input_len;
    size_t n = avail < sizeof(BOM) ? avail : sizeof(BOM);
    if (n == 0 && !lx->finished)
        return false;
    if (n > 0 && memcmp(lx->input, BOM, n) == 0) {
        if (n < sizeof(BOM)) {
            if (!lx->finished)
                return false;
        } else {
            lx->cur.pos = sizeof(BOM);
        }
    }
    lx->at_stream_start = false;
    return true;
}

/*
 * Consumes characters up to the next delimiter. Returns STEP_MORE if they
 * may continue beyond the input, so that a token is only classified once
 * its extent is known.
 */
static step scan_to_delimiter(scheme_lexer *lx, bool *invalid_utf8)
{
    for (;;) {
        unicode_codepoint cp;
        int len;
        switch (peek(lx, &cp, &len)) {
        case READ_OK:
            if (is_delimiter(cp))
                return STEP_TOKEN;
            advance(lx, cp, len);
            break;
        case READ_INVALID:
            *invalid_utf8 = true;
            skip_invalid_byte(lx);
            break;
        case READ_END:
            return lx->finished ? STEP_TOKEN : STEP_MORE;
        }
    }
}

/* Reports an error for a faulty token and skips the rest of it. */
static step fail_to_delimiter(scheme_lexer *lx, scheme_lexer_error error,
                              scheme_lexer_position start, scheme_token *tok)
{
    bool invalid_utf8 = false;
    *tok = make_error(error, start);
    return scan_to_delimiter(lx, &invalid_utf8);
}

/*
 * Comments may contain invalid UTF-8. The whole comment is consumed in that
 * case, and the first invalid byte is reported as an error.
 */
static step finish_comment(bool invalid, scheme_lexer_position invalid_at,
                           scheme_token *tok)
{
    if (!invalid)
        return STEP_SKIPPED;
    *tok = make_error(SCHEME_LEXER_ERROR_INVALID_UTF8, invalid_at);
    return STEP_TOKEN;
}

/* Called after the ';'. The line ending itself is left as whitespace. */
static step skip_line_comment(scheme_lexer *lx, scheme_token *tok)
{
    bool invalid = false;
    scheme_lexer_position invalid_at = { 0 };

    for (;;) {
        unicode_codepoint cp;
        int len;
        switch (peek(lx, &cp, &len)) {
        case READ_OK:
            if (cp == '\n' || cp == '\r')
                return finish_comment(invalid, invalid_at, tok);
            advance(lx, cp, len);
            break;
        case READ_INVALID:
            if (!invalid) {
                invalid = true;
                invalid_at = lx->cur.position;
            }
            skip_invalid_byte(lx);
            break;
        case READ_END:
            if (!lx->finished)
                return STEP_MORE;
            return finish_comment(invalid, invalid_at, tok);
        }
    }
}

/* Called after the opening "#|". Block comments nest. */
static step skip_block_comment(scheme_lexer *lx, scheme_lexer_position start,
                               scheme_token *tok)
{
    bool invalid = false;
    scheme_lexer_position invalid_at = { 0 };
    size_t depth = 1;

    for (;;) {
        unicode_codepoint cp, next;
        int len, next_len;
        switch (peek(lx, &cp, &len)) {
        case READ_OK:
            if (cp == '|' || cp == '#') {
                unicode_codepoint closing = cp == '|' ? '#' : '|';
                read_status r =
                    peek_at(lx, lx->cur.pos + (size_t)len, &next, &next_len);
                if (r == READ_END && !lx->finished)
                    return STEP_MORE;
                if (r == READ_OK && next == closing) {
                    advance(lx, cp, len);
                    advance(lx, next, next_len);
                    if (cp == '#')
                        depth++;
                    else if (--depth == 0)
                        return finish_comment(invalid, invalid_at, tok);
                    break;
                }
            }
            advance(lx, cp, len);
            break;
        case READ_INVALID:
            if (!invalid) {
                invalid = true;
                invalid_at = lx->cur.position;
            }
            skip_invalid_byte(lx);
            break;
        case READ_END:
            if (!lx->finished)
                return STEP_MORE;
            *tok = make_error(SCHEME_LEXER_ERROR_UNTERMINATED_COMMENT, start);
            return STEP_TOKEN;
        }
    }
}

typedef enum {
    ESCAPE_CHAR,        /* the escape stands for a character */
    ESCAPE_NOTHING,     /* a line continuation */
    ESCAPE_INVALID,
    ESCAPE_MORE
} escape_result;

/* Skips intraline whitespace; returns false if more input is needed. */
static bool skip_intraline_whitespace(scheme_lexer *lx)
{
    for (;;) {
        unicode_codepoint cp;
        int len;
        read_status r = peek(lx, &cp, &len);
        if (r == READ_END)
            return lx->finished;
        if (r != READ_OK || !is_intraline_whitespace(cp))
            return true;
        advance(lx, cp, len);
    }
}

/* Called after the '\' of a line continuation's first character. */
static escape_result read_line_continuation(scheme_lexer *lx)
{
    if (!skip_intraline_whitespace(lx))
        return ESCAPE_MORE;

    unicode_codepoint cp;
    int len;
    read_status r = peek(lx, &cp, &len);
    if (r == READ_END)
        return lx->finished ? ESCAPE_INVALID : ESCAPE_MORE;
    if (r != READ_OK || (cp != '\n' && cp != '\r'))
        return ESCAPE_INVALID;
    advance(lx, cp, len);

    if (cp == '\r') {
        r = peek(lx, &cp, &len);
        if (r == READ_END && !lx->finished)
            return ESCAPE_MORE;
        if (r == READ_OK && cp == '\n')
            advance(lx, cp, len);
    }
    return skip_intraline_whitespace(lx) ? ESCAPE_NOTHING : ESCAPE_MORE;
}

/* Called after "\x"; reads hex digits and the closing ';'. */
static escape_result read_hex_escape(scheme_lexer *lx, unicode_codepoint *out)
{
    unicode_codepoint value = 0;
    bool any = false, too_large = false;

    for (;;) {
        unicode_codepoint cp;
        int len;
        read_status r = peek(lx, &cp, &len);
        if (r == READ_END)
            return lx->finished ? ESCAPE_INVALID : ESCAPE_MORE;
        if (r != READ_OK)
            return ESCAPE_INVALID;
        if (cp == ';') {
            advance(lx, cp, len);
            if (!any || too_large || !unicode_is_scalar(value))
                return ESCAPE_INVALID;
            *out = value;
            return ESCAPE_CHAR;
        }
        int digit = hex_value(cp);
        if (digit < 0)
            return ESCAPE_INVALID;
        advance(lx, cp, len);
        any = true;
        if (value > 0x10FFFF)
            too_large = true;
        else
            value = value * 16 + (unicode_codepoint)digit;
    }
}

/* Called after a '\' in a string or a vertical-line identifier. */
static escape_result read_escape(scheme_lexer *lx, unicode_codepoint *out)
{
    unicode_codepoint cp;
    int len;
    read_status r = peek(lx, &cp, &len);
    if (r == READ_END)
        return lx->finished ? ESCAPE_INVALID : ESCAPE_MORE;
    if (r != READ_OK)
        return ESCAPE_INVALID;

    switch (cp) {
    case 'a':  *out = 0x07; break;
    case 'b':  *out = 0x08; break;
    case 't':  *out = 0x09; break;
    case 'n':  *out = 0x0A; break;
    case 'r':  *out = 0x0D; break;
    case '"':  *out = '"';  break;
    case '\\': *out = '\\'; break;
    case '|':  *out = '|';  break;
    case 'x':
    case 'X':
        advance(lx, cp, len);
        return read_hex_escape(lx, out);
    default:
        if (is_whitespace(cp))
            return read_line_continuation(lx);
        /* Left unconsumed, so that a '"' still ends the string. */
        return ESCAPE_INVALID;
    }
    advance(lx, cp, len);
    return ESCAPE_CHAR;
}

/*
 * Called after the opening '"' or '|'. Errors inside are collected and
 * reported once the closing quote is reached.
 */
static step lex_quoted(scheme_lexer *lx, unicode_codepoint quote,
                       scheme_lexer_position start, scheme_token *tok)
{
    size_t text_offset = chainbuf_size(lx->text);
    error_state e = { 0 };

    for (;;) {
        unicode_codepoint cp;
        int len;
        switch (peek(lx, &cp, &len)) {
        case READ_END:
            if (!lx->finished)
                return STEP_MORE;
            chainbuf_truncate(lx->text, text_offset);
            *tok = make_error(quote == '"'
                                  ? SCHEME_LEXER_ERROR_UNTERMINATED_STRING
                                  : SCHEME_LEXER_ERROR_UNTERMINATED_IDENTIFIER,
                              start);
            return STEP_TOKEN;
        case READ_INVALID:
            note_error(&e, SCHEME_LEXER_ERROR_INVALID_UTF8);
            skip_invalid_byte(lx);
            continue;
        case READ_OK:
            break;
        }

        advance(lx, cp, len);
        if (cp == quote) {
            scheme_token_type type = quote == '"' ? SCHEME_TOKEN_STRING
                                                  : SCHEME_TOKEN_IDENTIFIER;
            return text_token(lx, type, text_offset, start, &e, tok);
        }
        if (cp != '\\') {
            append_text(lx, lx->input + lx->cur.pos - (size_t)len,
                        (size_t)len, &e);
            continue;
        }

        unicode_codepoint value;
        switch (read_escape(lx, &value)) {
        case ESCAPE_CHAR:
            append_codepoint(lx, value, &e);
            break;
        case ESCAPE_NOTHING:
            break;
        case ESCAPE_INVALID:
            note_error(&e, SCHEME_LEXER_ERROR_INVALID_ESCAPE);
            break;
        case ESCAPE_MORE:
            return STEP_MORE;
        }
    }
}

/* Called after "#\". */
static step lex_character(scheme_lexer *lx, scheme_lexer_position start,
                          scheme_token *tok)
{
    unicode_codepoint first;
    int len;
    switch (peek(lx, &first, &len)) {
    case READ_END:
        if (!lx->finished)
            return STEP_MORE;
        *tok = make_error(SCHEME_LEXER_ERROR_INVALID_CHARACTER, start);
        return STEP_TOKEN;
    case READ_INVALID:
        skip_invalid_byte(lx);
        return fail_to_delimiter(lx, SCHEME_LEXER_ERROR_INVALID_UTF8, start,
                                 tok);
    case READ_OK:
        break;
    }

    size_t name_start = lx->cur.pos;
    advance(lx, first, len);
    bool invalid_utf8 = false;
    if (scan_to_delimiter(lx, &invalid_utf8) == STEP_MORE)
        return STEP_MORE;
    if (invalid_utf8) {
        *tok = make_error(SCHEME_LEXER_ERROR_INVALID_UTF8, start);
        return STEP_TOKEN;
    }

    *tok = make_token(SCHEME_TOKEN_CHARACTER, start);
    if (lx->cur.pos == name_start + (size_t)len) {
        tok->value.character = first;
        return STEP_TOKEN;
    }

    const uint8_t *name = lx->input + name_start;
    size_t name_len = lx->cur.pos - name_start;
    uint8_t *folded = NULL;
    if (lx->fold_case) {
        folded = unicode_foldcase_utf8(name, name_len, &name_len);
        if (folded == NULL) {
            *tok = make_error(SCHEME_LEXER_ERROR_OUT_OF_MEMORY, start);
            return STEP_TOKEN;
        }
        name = folded;
    }

    bool found = false;
    for (size_t i = 0; i < sizeof(CHARACTER_NAMES) / sizeof(*CHARACTER_NAMES);
         i++) {
        if (name_len == strlen(CHARACTER_NAMES[i].name)
            && memcmp(name, CHARACTER_NAMES[i].name, name_len) == 0) {
            tok->value.character = CHARACTER_NAMES[i].value;
            found = true;
        }
    }

    if (!found && (name[0] == 'x' || name[0] == 'X')) {
        unicode_codepoint value = 0;
        found = true;
        for (size_t i = 1; i < name_len && found; i++) {
            int digit = hex_value(name[i]);
            if (digit < 0 || value > 0x10FFFF)
                found = false;
            else
                value = value * 16 + (unicode_codepoint)digit;
        }
        found = found && unicode_is_scalar(value);
        tok->value.character = value;
    }

    free(folded);
    if (!found)
        *tok = make_error(SCHEME_LEXER_ERROR_INVALID_CHARACTER, start);
    return STEP_TOKEN;
}

/* Called after "#!". Directives are treated like comments. */
static step lex_directive(scheme_lexer *lx, scheme_lexer_position start,
                          scheme_token *tok)
{
    size_t name_start = lx->cur.pos;
    bool invalid_utf8 = false;
    if (scan_to_delimiter(lx, &invalid_utf8) == STEP_MORE)
        return STEP_MORE;

    const uint8_t *name = lx->input + name_start;
    size_t name_len = lx->cur.pos - name_start;
    if (!invalid_utf8 && equals_ignoring_case(name, name_len, "fold-case")) {
        lx->fold_case = true;
        return STEP_SKIPPED;
    }
    if (!invalid_utf8
        && equals_ignoring_case(name, name_len, "no-fold-case")) {
        lx->fold_case = false;
        return STEP_SKIPPED;
    }
    *tok = make_error(invalid_utf8 ? SCHEME_LEXER_ERROR_INVALID_UTF8
                                   : SCHEME_LEXER_ERROR_INVALID_DIRECTIVE,
                      start);
    return STEP_TOKEN;
}

/* Called after a '#' followed by a digit: "#n=" or "#n#". */
static step lex_label(scheme_lexer *lx, scheme_lexer_position start,
                      scheme_token *tok)
{
    size_t label = 0;
    bool too_large = false;

    for (;;) {
        unicode_codepoint cp;
        int len;
        read_status r = peek(lx, &cp, &len);
        if (r == READ_END && !lx->finished)
            return STEP_MORE;
        if (r == READ_OK && is_digit(cp)) {
            advance(lx, cp, len);
            size_t digit = cp - '0';
            if (label > (SIZE_MAX - digit) / 10)
                too_large = true;
            else
                label = label * 10 + digit;
            continue;
        }
        if (r == READ_OK && (cp == '=' || cp == '#')) {
            advance(lx, cp, len);
            if (too_large) {
                *tok = make_error(SCHEME_LEXER_ERROR_INVALID_LABEL, start);
                return STEP_TOKEN;
            }
            *tok = make_token(cp == '=' ? SCHEME_TOKEN_LABEL_DEF
                                        : SCHEME_TOKEN_LABEL_REF,
                              start);
            tok->value.label = label;
            return STEP_TOKEN;
        }
        return fail_to_delimiter(lx, SCHEME_LEXER_ERROR_INVALID_HASH_SYNTAX,
                                 start, tok);
    }
}

/* Called after a '#' at token_start. */
static step lex_hash(scheme_lexer *lx, size_t token_start,
                     scheme_lexer_position start, scheme_token *tok)
{
    unicode_codepoint cp;
    int len;
    read_status r = peek(lx, &cp, &len);
    if (r == READ_END) {
        if (!lx->finished)
            return STEP_MORE;
        *tok = make_error(SCHEME_LEXER_ERROR_INVALID_HASH_SYNTAX, start);
        return STEP_TOKEN;
    }

    if (r == READ_OK) {
        switch (cp) {
        case '(':
            advance(lx, cp, len);
            *tok = make_token(SCHEME_TOKEN_VECTOR_START, start);
            return STEP_TOKEN;
        case '|':
            advance(lx, cp, len);
            return skip_block_comment(lx, start, tok);
        case ';':
            advance(lx, cp, len);
            *tok = make_token(SCHEME_TOKEN_DATUM_COMMENT, start);
            return STEP_TOKEN;
        case '\\':
            advance(lx, cp, len);
            return lex_character(lx, start, tok);
        case '!':
            advance(lx, cp, len);
            return lex_directive(lx, start, tok);
        default:
            if (is_digit(cp))
                return lex_label(lx, start, tok);
            break;
        }
    }

    bool invalid_utf8 = false;
    if (scan_to_delimiter(lx, &invalid_utf8) == STEP_MORE)
        return STEP_MORE;
    if (invalid_utf8) {
        *tok = make_error(SCHEME_LEXER_ERROR_INVALID_UTF8, start);
        return STEP_TOKEN;
    }

    const uint8_t *text = lx->input + token_start;
    size_t text_len = lx->cur.pos - token_start;

    if (equals_ignoring_case(text, text_len, "#u8")
        && peek(lx, &cp, &len) == READ_OK && cp == '(') {
        advance(lx, cp, len);
        *tok = make_token(SCHEME_TOKEN_BYTEVECTOR_START, start);
        return STEP_TOKEN;
    }

    bool is_true = equals_ignoring_case(text, text_len, "#t")
                   || equals_ignoring_case(text, text_len, "#true");
    bool is_false = equals_ignoring_case(text, text_len, "#f")
                    || equals_ignoring_case(text, text_len, "#false");
    if (is_true || is_false) {
        *tok = make_token(SCHEME_TOKEN_BOOLEAN, start);
        tok->value.boolean = is_true;
        return STEP_TOKEN;
    }

    if (is_number(text, text_len)) {
        error_state e = { 0 };
        size_t text_offset = chainbuf_size(lx->text);
        append_text(lx, text, text_len, &e);
        return text_token(lx, SCHEME_TOKEN_NUMBER, text_offset, start, &e,
                          tok);
    }

    *tok = make_error(SCHEME_LEXER_ERROR_INVALID_HASH_SYNTAX, start);
    return STEP_TOKEN;
}

/* A dot, number or identifier starting at token_start. */
static step lex_atom(scheme_lexer *lx, size_t token_start,
                     scheme_lexer_position start, scheme_token *tok)
{
    bool invalid_utf8 = false;
    if (scan_to_delimiter(lx, &invalid_utf8) == STEP_MORE)
        return STEP_MORE;
    if (invalid_utf8) {
        *tok = make_error(SCHEME_LEXER_ERROR_INVALID_UTF8, start);
        return STEP_TOKEN;
    }

    const uint8_t *text = lx->input + token_start;
    size_t text_len = lx->cur.pos - token_start;

    if (text_len == 1 && text[0] == '.') {
        *tok = make_token(SCHEME_TOKEN_DOT, start);
        return STEP_TOKEN;
    }

    error_state e = { 0 };
    size_t text_offset = chainbuf_size(lx->text);

    if (is_number(text, text_len)) {
        append_text(lx, text, text_len, &e);
        return text_token(lx, SCHEME_TOKEN_NUMBER, text_offset, start, &e,
                          tok);
    }

    if (!is_identifier(text, text_len)) {
        *tok = make_error(SCHEME_LEXER_ERROR_INVALID_TOKEN, start);
        return STEP_TOKEN;
    }

    if (lx->fold_case) {
        size_t folded_len;
        uint8_t *folded = unicode_foldcase_utf8(text, text_len, &folded_len);
        if (folded == NULL)
            note_error(&e, SCHEME_LEXER_ERROR_OUT_OF_MEMORY);
        else
            append_text(lx, folded, folded_len, &e);
        free(folded);
    } else {
        append_text(lx, text, text_len, &e);
    }
    return text_token(lx, SCHEME_TOKEN_IDENTIFIER, text_offset, start, &e,
                      tok);
}

static step lex_one(scheme_lexer *lx, scheme_token *tok)
{
    scheme_lexer_position start = lx->cur.position;
    size_t token_start = lx->cur.pos;
    unicode_codepoint cp;
    int len;

    switch (peek(lx, &cp, &len)) {
    case READ_END:
        if (!lx->finished)
            return STEP_MORE;
        *tok = make_token(SCHEME_TOKEN_EOF, start);
        return STEP_TOKEN;
    case READ_INVALID:
        skip_invalid_byte(lx);
        *tok = make_error(SCHEME_LEXER_ERROR_INVALID_UTF8, start);
        return STEP_TOKEN;
    case READ_OK:
        break;
    }

    advance(lx, cp, len);
    if (is_whitespace(cp))
        return STEP_SKIPPED;

    scheme_token_type type;
    switch (cp) {
    case ';':
        return skip_line_comment(lx, tok);
    case '#':
        return lex_hash(lx, token_start, start, tok);
    case '"':
    case '|':
        return lex_quoted(lx, cp, start, tok);
    case '[': case ']': case '{': case '}':
        *tok = make_error(SCHEME_LEXER_ERROR_RESERVED_CHAR, start);
        return STEP_TOKEN;
    case '(':  type = SCHEME_TOKEN_LPAREN;     break;
    case ')':  type = SCHEME_TOKEN_RPAREN;     break;
    case '\'': type = SCHEME_TOKEN_QUOTE;      break;
    case '`':  type = SCHEME_TOKEN_QUASIQUOTE; break;
    case ',': {
        read_status r = peek(lx, &cp, &len);
        if (r == READ_END && !lx->finished)
            return STEP_MORE;
        type = SCHEME_TOKEN_UNQUOTE;
        if (r == READ_OK && cp == '@') {
            advance(lx, cp, len);
            type = SCHEME_TOKEN_UNQUOTE_SPLICING;
        }
        break;
    }
    default:
        return lex_atom(lx, token_start, start, tok);
    }
    *tok = make_token(type, start);
    return STEP_TOKEN;
}

scheme_lexer *scheme_lexer_new(void)
{
    scheme_lexer *lx = calloc(1, sizeof(*lx));
    if (lx == NULL)
        return NULL;
    lx->text = chainbuf_new();
    if (lx->text == NULL) {
        free(lx);
        return NULL;
    }
    lx->cur.position.line = 1;
    lx->cur.position.column = 1;
    lx->at_stream_start = true;
    return lx;
}

void scheme_lexer_free(scheme_lexer *lx)
{
    if (lx == NULL)
        return;
    chainbuf_free(lx->text);
    free(lx->input);
    free(lx);
}

bool scheme_lexer_feed(scheme_lexer *lx, const uint8_t *data, size_t len)
{
    assert(!lx->finished);

    /* Between tokens, everything before the cursor has been consumed. */
    if (lx->cur.pos > 0) {
        lx->input_len -= lx->cur.pos;
        memmove(lx->input, lx->input + lx->cur.pos, lx->input_len);
        lx->cur.pos = 0;
    }

    if (len > lx->input_cap - lx->input_len) {
        size_t cap = lx->input_cap > 0 ? lx->input_cap : 1024;
        while (cap - lx->input_len < len) {
            if (cap > SIZE_MAX / 2)
                return false;
            cap *= 2;
        }
        uint8_t *input = realloc(lx->input, cap);
        if (input == NULL)
            return false;
        lx->input = input;
        lx->input_cap = cap;
    }

    if (len > 0)
        memcpy(lx->input + lx->input_len, data, len);
    lx->input_len += len;
    return true;
}

void scheme_lexer_finish(scheme_lexer *lx)
{
    lx->finished = true;
}

scheme_token scheme_lexer_next(scheme_lexer *lx)
{
    if (lx->at_stream_start && !skip_bom(lx))
        return make_token(SCHEME_TOKEN_INCOMPLETE, lx->cur.position);

    for (;;) {
        cursor mark = lx->cur;
        size_t text_mark = chainbuf_size(lx->text);
        bool fold_case = lx->fold_case;
        scheme_token tok;

        switch (lex_one(lx, &tok)) {
        case STEP_TOKEN:
            return tok;
        case STEP_SKIPPED:
            break;
        case STEP_MORE:
            lx->cur = mark;
            lx->fold_case = fold_case;
            chainbuf_truncate(lx->text, text_mark);
            return make_token(SCHEME_TOKEN_INCOMPLETE, mark.position);
        }
    }
}

bool scheme_lexer_has_pending_input(const scheme_lexer *lx)
{
    return lx->cur.pos < lx->input_len;
}

void scheme_lexer_text(const scheme_lexer *lx, const scheme_token *tok,
                       uint8_t *dst)
{
    chainbuf_read(lx->text, tok->text_offset, tok->text_len, dst);
}

void scheme_lexer_clear_text(scheme_lexer *lx)
{
    chainbuf_truncate(lx->text, 0);
}

void scheme_lexer_restart(scheme_lexer *lx, scheme_lexer_position position,
                          bool after_cr, bool at_stream_start)
{
    lx->input_len = 0;
    lx->cur.pos = 0;
    lx->cur.position = position;
    lx->cur.after_cr = after_cr;
    lx->at_stream_start = at_stream_start;
    lx->finished = false;
    chainbuf_truncate(lx->text, 0);
}

const uint8_t *scheme_lexer_pending_input(const scheme_lexer *lx,
                                          size_t *len)
{
    *len = lx->input_len - lx->cur.pos;
    return lx->input + lx->cur.pos;
}

void scheme_lexer_set_fold_case(scheme_lexer *lx, bool fold_case)
{
    lx->fold_case = fold_case;
}

bool scheme_lexer_is_identifier_utf8(const uint8_t *s, size_t len)
{
    return is_identifier(s, len) && !is_number(s, len);
}

const char *scheme_lexer_error_message(scheme_lexer_error error)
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
    return "unknown error";
}
