#include "check.h"
#include "printer.h"
#include "reader.h"
#include "str.h"
#include "symbol.h"
#include "vector.h"

#include <stdlib.h>

static scheme_gc *gc;

static scheme_value cadr(scheme_value v)
{
    return scheme_car(scheme_cdr(v));
}

static scheme_value cddr(scheme_value v)
{
    return scheme_cdr(scheme_cdr(v));
}

static scheme_value caddr(scheme_value v)
{
    return scheme_car(cddr(v));
}

static scheme_value input_n(const char *text, size_t len)
{
    scheme_value port = scheme_false();
    CHECK_EQ_INT(scheme_open_input_utf8(gc, (const uint8_t *)text, len,
                                        &port),
                 SCHEME_OK);
    return port;
}

static scheme_value input(const char *text)
{
    return input_n(text, strlen(text));
}

/* The written form of v; the caller frees it. */
static char *written(scheme_value v, scheme_write_style style)
{
    scheme_value out;
    SCHEME_GC_PROTECT(gc, v);
    CHECK_EQ_INT(scheme_open_output_string(gc, &out), SCHEME_OK);
    SCHEME_GC_UNPROTECT(gc, v);
    CHECK_EQ_INT(scheme_write(gc, v, out, style), SCHEME_OK);
    const scheme__port *p = scheme__port_of(out);
    char *text = malloc(p->len + 1);
    memcpy(text, p->buffer, p->len);
    text[p->len] = '\0';
    return text;
}

/* Reads the first datum of text and compares its written form. */
static void check_read(int line, const char *text, scheme_write_style style,
                       const char *expected)
{
    scheme_value d = scheme_false();
    scheme_read_error error;
    scheme_status s = scheme_read(gc, input(text), NULL, &d, &error);
    check_count++;
    if (s != SCHEME_OK) {
        check_failures++;
        fprintf(stderr, "%s:%d: FAILED: reading \"%s\": status %d\n",
                __FILE__, line, text, (int)s);
        return;
    }
    char *w = written(d, style);
    check_count++;
    if (strcmp(w, expected) != 0) {
        check_failures++;
        fprintf(stderr, "%s:%d: FAILED: \"%s\" reads as \"%s\", "
                "expected \"%s\"\n", __FILE__, line, text, w, expected);
    }
    free(w);
}

#define READS(text, expected) \
    check_read(__LINE__, text, SCHEME_WRITE_SHARED, expected)

/* Checks the first read error in text. */
static void check_error(int line, const char *text,
                        scheme_read_error_kind kind, size_t err_line,
                        size_t err_column)
{
    scheme_value d;
    scheme_read_error error = { 0 };
    scheme_value port = input(text);
    scheme_status s;
    SCHEME_GC_PROTECT(gc, port);
    do
        s = scheme_read(gc, port, NULL, &d, &error);
    while (s == SCHEME_OK && !scheme_is_eof(d));
    SCHEME_GC_UNPROTECT(gc, port);
    check_count++;
    if (s != SCHEME_ERROR_READ || error.kind != kind
        || error.position.line != err_line
        || error.position.column != err_column) {
        check_failures++;
        fprintf(stderr, "%s:%d: FAILED: \"%s\": status %d, kind %d at "
                "%zu:%zu, expected kind %d at %zu:%zu\n", __FILE__, line,
                text, (int)s, (int)error.kind, error.position.line,
                error.position.column, (int)kind, err_line, err_column);
    }
}

#define READ_ERROR(text, kind, line, column) \
    check_error(__LINE__, text, SCHEME_READ_ERROR_##kind, line, column)

static void test_data(void)
{
    READS("42", "42");
    READS("  ; comment\n -1/2 ", "-1/2");
    READS("#e1.25", "5/4");
    READS("1e3", "1000.0");
    READS("#x-FF", "-255");
    READS("+inf.0", "+inf.0");
    READS("1+2i", "1+2i");
    READS("#t", "#t");
    READS("#false", "#f");
    READS("#\\a", "#\\a");
    READS("#\\space", "#\\space");
    READS("#\\x3bb", "#\\\xCE\xBB");
    READS("\"a\\tb\\x41;\"", "\"a\\tbA\"");
    READS("abc", "abc");
    READS("|a b|", "|a b|");
    READS("|\\x41;|", "A");
    READS("()", "()");
    READS("(a)", "(a)");
    READS("(a b c)", "(a b c)");
    READS("(a . b)", "(a . b)");
    READS("(a b . c)", "(a b . c)");
    READS("(a . (b c))", "(a b c)");
    READS("(a . ())", "(a)");
    READS("#()", "#()");
    READS("#(1 (2) #(3))", "#(1 (2) #(3))");
    READS("#u8()", "#u8()");
    READS("#u8(0 255 #xff)", "#u8(0 255 255)");
    READS("'a", "(quote a)");
    READS("`(a ,b ,@c)",
          "(quasiquote (a (unquote b) (unquote-splicing c)))");
    READS("''a", "(quote (quote a))");
    READS("'()", "(quote ())");
    READS("(1 #;2 3)", "(1 3)");
    READS("(1 #;#;2 3 4)", "(1 4)");
    READS("#;(a b) c", "c");
    READS("(1 #| block |# 2)", "(1 2)");
    READS("(1 . #;2 3)", "(1 . 3)");
    READS("(1 . 3 #;4)", "(1 . 3)");
    READS("#!fold-case (ABC #\\A #\\SPACE \"X\")", "(abc #\\A #\\space \"X\")");
}

static void test_labels(void)
{
    READS("(#0=a #0#)", "(a a)");
    READS("(#0=(a) #0#)", "(#0=(a) #0#)");
    READS("#0=(a . #0#)", "#0=(a . #0#)");
    READS("#0=(#0#)", "#0=(#0#)");
    READS("#0=#(1 #0#)", "#0=#(1 #0#)");
    READS("#0=(1 #(2 #0#))", "#0=(1 #(2 #0#))");
    READS("(1 . #0=(2 . #0#))", "(1 . #0=(2 . #0#))");
    READS("#0=#1=(a)", "(a)");
    READS("#0=(#1=#0# . #1#)", "#0=(#0# . #0#)");
    READS("(#5=(x) #3=(y #5#) #3#)", "(#0=(x) #1=(y #0#) #1#)");
    READS("'#0=(a . #0#)", "(quote #0=(a . #0#))");
    READS("#0='#0#", "#0=(quote #0#)");
    READS("(#0=\"s\" #0#)", "(\"s\" \"s\")");
    READS("(#1=(a) #2=#1# #2#)", "(#0=(a) #0# #0#)");

    /* Labels belong to one datum. */
    scheme_value port = input("#0=a #0#");
    SCHEME_GC_PROTECT(gc, port);
    scheme_value d;
    scheme_read_error error;
    CHECK_EQ_INT(scheme_read(gc, port, NULL, &d, &error), SCHEME_OK);
    CHECK_EQ_INT(scheme_read(gc, port, NULL, &d, &error), SCHEME_ERROR_READ);
    CHECK_EQ_INT(error.kind, SCHEME_READ_ERROR_UNDEFINED_LABEL);
    SCHEME_GC_UNPROTECT(gc, port);

    /* The placeholders are gone: the cycle closes on the list itself. */
    CHECK_EQ_INT(scheme_read(gc, input("#0=(a b . #0#)"), NULL, &d, NULL),
                 SCHEME_OK);
    CHECK(scheme_is_eq(cddr(d), d));
    CHECK_EQ_INT(scheme_read(gc, input("#0=#(#0# x)"), NULL, &d, NULL),
                 SCHEME_OK);
    CHECK(scheme_is_eq(scheme_vector_ref(d, 0), d));
}

static void test_errors(void)
{
    READ_ERROR(")", UNEXPECTED_CLOSE, 1, 1);
    READ_ERROR("(a))", UNEXPECTED_CLOSE, 1, 4);
    READ_ERROR("(a . )", UNEXPECTED_CLOSE, 1, 6);
    READ_ERROR("')", UNEXPECTED_CLOSE, 1, 2);
    READ_ERROR("#0=)", UNEXPECTED_CLOSE, 1, 4);
    READ_ERROR("(#;)", UNEXPECTED_CLOSE, 1, 4);
    READ_ERROR(". a", UNEXPECTED_DOT, 1, 1);
    READ_ERROR("( . a)", UNEXPECTED_DOT, 1, 3);
    READ_ERROR("(a . b . c)", UNEXPECTED_DOT, 1, 8);
    READ_ERROR("#(a . b)", UNEXPECTED_DOT, 1, 5);
    READ_ERROR("#u8(1 . 2)", UNEXPECTED_DOT, 1, 7);
    READ_ERROR("'.", UNEXPECTED_DOT, 1, 2);
    READ_ERROR("(a . b c)", DATUM_AFTER_DOT, 1, 8);
    READ_ERROR("(a . b (c))", DATUM_AFTER_DOT, 1, 8);
    READ_ERROR("(a\n (b", UNEXPECTED_EOF, 2, 2);
    READ_ERROR("'", UNEXPECTED_EOF, 1, 1);
    READ_ERROR("#;", UNEXPECTED_EOF, 1, 1);
    READ_ERROR("#0=", UNEXPECTED_EOF, 1, 1);
    READ_ERROR("#(", UNEXPECTED_EOF, 1, 1);
    READ_ERROR(" 1/0", INVALID_NUMBER, 1, 2);
    READ_ERROR("#u8(1 256)", INVALID_BYTE, 1, 7);
    READ_ERROR("#u8(a)", INVALID_BYTE, 1, 5);
    READ_ERROR("#u8(1.0)", INVALID_BYTE, 1, 5);
    READ_ERROR("#u8(-1)", INVALID_BYTE, 1, 5);
    READ_ERROR("#0#", UNDEFINED_LABEL, 1, 1);
    READ_ERROR("(#0=a #1#)", UNDEFINED_LABEL, 1, 7);
    READ_ERROR("(#0=a #0=b)", DUPLICATE_LABEL, 1, 7);
    READ_ERROR("#0=#0#", LABEL_LOOP, 1, 1);
    READ_ERROR("(#0=#1=#0#)", LABEL_LOOP, 1, 2);
    READ_ERROR("x #\\nonsense", LEXICAL, 1, 3);
    READ_ERROR("\"abc", LEXICAL, 1, 1);

    scheme_value d;
    scheme_read_error error;
    CHECK_EQ_INT(scheme_read(gc, input("#\\bogus"), NULL, &d, &error),
                 SCHEME_ERROR_READ);
    CHECK_EQ_INT(error.kind, SCHEME_READ_ERROR_LEXICAL);
    CHECK_EQ_INT(error.lexer_error, SCHEME_LEXER_ERROR_INVALID_CHARACTER);
    CHECK(strcmp(scheme_read_error_message(&error),
                 "invalid character name") == 0);
    CHECK_EQ_INT(scheme_read(gc, input(")"), NULL, &d, NULL),
                 SCHEME_ERROR_READ);
    CHECK_EQ_INT(scheme_read(gc, input("#e1e1000001"), NULL, &d, NULL),
                 SCHEME_ERROR_RESTRICTION);

    /* Reading resumes after the faulty token. */
    scheme_value port = input("1/0 5 (a . b c) d");
    SCHEME_GC_PROTECT(gc, port);
    CHECK_EQ_INT(scheme_read(gc, port, NULL, &d, &error), SCHEME_ERROR_READ);
    CHECK_EQ_INT(scheme_read(gc, port, NULL, &d, &error), SCHEME_OK);
    CHECK_EQ_INT(scheme_fixnum_value(d), 5);
    CHECK_EQ_INT(scheme_read(gc, port, NULL, &d, &error), SCHEME_ERROR_READ);
    CHECK_EQ_INT(scheme_read(gc, port, NULL, &d, &error), SCHEME_ERROR_READ);
    CHECK_EQ_INT(error.kind, SCHEME_READ_ERROR_UNEXPECTED_CLOSE);
    CHECK_EQ_INT(scheme_read(gc, port, NULL, &d, &error), SCHEME_OK);
    CHECK(scheme_is_symbol(d));
    SCHEME_GC_UNPROTECT(gc, port);
}

static void test_eof(void)
{
    scheme_value d;
    CHECK_EQ_INT(scheme_read(gc, input(""), NULL, &d, NULL), SCHEME_OK);
    CHECK(scheme_is_eof(d));
    CHECK_EQ_INT(scheme_read(gc, input(" ; x\n #| y |# #;z "), NULL, &d,
                             NULL),
                 SCHEME_OK);
    CHECK(scheme_is_eof(d));

    scheme_value port = input("a");
    SCHEME_GC_PROTECT(gc, port);
    CHECK_EQ_INT(scheme_read(gc, port, NULL, &d, NULL), SCHEME_OK);
    CHECK(scheme_is_symbol(d));
    CHECK_EQ_INT(scheme_read(gc, port, NULL, &d, NULL), SCHEME_OK);
    CHECK(scheme_is_eof(d));
    CHECK_EQ_INT(scheme_read(gc, port, NULL, &d, NULL), SCHEME_OK);
    CHECK(scheme_is_eof(d));
    SCHEME_GC_UNPROTECT(gc, port);
}

static void check_position(int line, const scheme_source_map *map,
                           scheme_value v, bool car, size_t l, size_t c)
{
    scheme_lexer_position pos = { 0, 0 };
    bool found = car ? scheme_source_map_find_car(map, v, &pos)
                     : scheme_source_map_find(map, v, &pos);
    check_count++;
    if (!found || pos.line != l || pos.column != c) {
        check_failures++;
        fprintf(stderr, "%s:%d: FAILED: position %d %zu:%zu, "
                "expected %zu:%zu\n", __FILE__, line, (int)found, pos.line,
                pos.column, l, c);
    }
}

#define POSITION(map, v, l, c) check_position(__LINE__, map, v, false, l, c)
#define CAR_POSITION(map, v, l, c) \
    check_position(__LINE__, map, v, true, l, c)

static void test_source_map(void)
{
    scheme_source_map *map = scheme_source_map_new();
    scheme_value port = input("(a\n  (b \"c\")\n #(d) . e) 'x\n(");
    SCHEME_GC_PROTECT(gc, port);
    scheme_value d = scheme_false(), q = scheme_false();
    SCHEME_GC_PROTECT(gc, d);
    SCHEME_GC_PROTECT(gc, q);
    CHECK_EQ_INT(scheme_read(gc, port, map, &d, NULL), SCHEME_OK);
    POSITION(map, d, 1, 1);
    CAR_POSITION(map, d, 1, 2);
    scheme_value inner = cadr(d);
    POSITION(map, inner, 2, 3);
    CAR_POSITION(map, scheme_cdr(d), 2, 3);
    CAR_POSITION(map, inner, 2, 4);
    CAR_POSITION(map, scheme_cdr(inner), 2, 6);
    POSITION(map, caddr(d), 3, 2);
    CAR_POSITION(map, cddr(d), 3, 2);

    CHECK_EQ_INT(scheme_read(gc, port, map, &q, NULL), SCHEME_OK);
    POSITION(map, q, 3, 12);
    CAR_POSITION(map, q, 3, 12);
    CAR_POSITION(map, scheme_cdr(q), 3, 13);

    /* A failed read adds nothing; earlier entries stay. */
    scheme_value e;
    CHECK_EQ_INT(scheme_read(gc, port, map, &e, NULL), SCHEME_ERROR_READ);
    POSITION(map, d, 1, 1);

    scheme_lexer_position pos;
    CHECK(!scheme_source_map_find(map, scheme_make_fixnum(1), &pos));
    CHECK(!scheme_source_map_find_car(map, scheme_false(), &pos));
    CHECK(!scheme_source_map_find(map, scheme_car(d), &pos));
    SCHEME_GC_UNPROTECT(gc, q);
    SCHEME_GC_UNPROTECT(gc, d);
    SCHEME_GC_UNPROTECT(gc, port);
    scheme_source_map_free(map);
    scheme_source_map_free(NULL);
}

/* Data are mutable and freshly allocated. */
static void test_mutable(void)
{
    scheme_value d;
    CHECK_EQ_INT(scheme_read(gc, input("(\"ab\" \"ab\")"), NULL, &d, NULL),
                 SCHEME_OK);
    scheme_value s = scheme_car(d);
    CHECK(!scheme_is_eq(s, cadr(d)));
    CHECK(scheme_string_set(gc, s, 0, 'x'));
}

static char *repeat(const char *unit, size_t n, const char *tail)
{
    size_t u = strlen(unit), t = strlen(tail);
    char *s = malloc(u * n + t + 1);
    for (size_t i = 0; i < n; i++)
        memcpy(s + i * u, unit, u);
    memcpy(s + u * n, tail, t + 1);
    return s;
}

/* Deep and long data, read and written without recursion. */
static void test_large(void)
{
    enum { N = 1000000 };
    scheme_value d = scheme_false();
    SCHEME_GC_PROTECT(gc, d);

    char *open = repeat("(", N, "");
    char *text = malloc(2 * N + 1);
    memcpy(text, open, N);
    memset(text + N, ')', N);
    text[2 * N] = '\0';
    CHECK_EQ_INT(scheme_read(gc, input(text), NULL, &d, NULL), SCHEME_OK);
    char *w = written(d, SCHEME_WRITE);
    CHECK(strcmp(w, text) == 0);
    free(w);
    w = written(d, SCHEME_WRITE_SIMPLE);
    CHECK(strcmp(w, text) == 0);
    free(w);
    free(text);

    scheme_read_error error;
    CHECK_EQ_INT(scheme_read(gc, input(open), NULL, &d, &error),
                 SCHEME_ERROR_READ);
    CHECK_EQ_INT(error.kind, SCHEME_READ_ERROR_UNEXPECTED_EOF);
    CHECK_EQ_INT(error.position.column, N);
    free(open);

    text = repeat("'", N, "x");
    CHECK_EQ_INT(scheme_read(gc, input(text), NULL, &d, NULL), SCHEME_OK);
    size_t depth = 0;
    while (scheme_is_pair(d)) {
        d = cadr(d);
        depth++;
    }
    CHECK_EQ_INT(depth, N);
    free(text);

    text = repeat("#(", N / 4, "");
    char *closing = repeat(")", N / 4, "");
    char *vectors = malloc(strlen(text) + strlen(closing) + 1);
    strcpy(vectors, text);
    strcat(vectors, closing);
    CHECK_EQ_INT(scheme_read(gc, input(vectors), NULL, &d, NULL), SCHEME_OK);
    w = written(d, SCHEME_WRITE_SHARED);
    CHECK(strcmp(w, vectors) == 0);
    free(w);
    free(vectors);
    free(closing);
    free(text);

    /* A long list with a source map; collections happen along the way. */
    text = repeat("x ", N, ")");
    text[0] = '(';
    scheme_source_map *map = scheme_source_map_new();
    CHECK_EQ_INT(scheme_read(gc, input(text), map, &d, NULL), SCHEME_OK);
    scheme_gc_collect(gc);
    size_t length = 0, misplaced = 0;
    for (scheme_value l = d; scheme_is_pair(l); l = scheme_cdr(l)) {
        scheme_lexer_position pos;
        length++;
        if (!scheme_source_map_find_car(map, l, &pos)
            || pos.column != 2 * length + 1
            || !scheme_is_symbol(scheme_car(l)))
            misplaced++;
    }
    CHECK_EQ_INT(length, N - 1);
    CHECK_EQ_INT(misplaced, 0);
    scheme_source_map_free(map);
    free(text);

    SCHEME_GC_UNPROTECT(gc, d);
}

/* Many labels in one datum, written back with the same structure. */
static void test_many_labels(void)
{
    enum { N = 20000 };
    char *text = malloc(N * 32 + 16);
    size_t len = 0;
    text[len++] = '(';
    for (int i = 0; i < N; i++)
        len += (size_t)sprintf(text + len, "#%d=(%d) ", i, i);
    for (int i = N - 1; i >= 0; i--)
        len += (size_t)sprintf(text + len, "#%d# ", i);
    text[len - 1] = ')';
    text[len] = '\0';

    scheme_value d;
    CHECK_EQ_INT(scheme_read(gc, input(text), NULL, &d, NULL), SCHEME_OK);
    char *w = written(d, SCHEME_WRITE_SHARED);
    CHECK(strcmp(w, text) == 0);
    free(w);
    free(text);
}

int main(void)
{
    gc = scheme_gc_new();
    test_data();
    test_labels();
    test_errors();
    test_eof();
    test_source_map();
    test_mutable();
    test_large();
    test_many_labels();
    scheme_gc_free(gc);
    return CHECK_DONE();
}
