#include "check.h"
#include "bytevector.h"
#include "printer.h"
#include "reader.h"
#include "str.h"
#include "symbol.h"
#include "vector.h"

#include <stdlib.h>

static scheme_gc *gc;

static scheme_value parse(const char *text)
{
    scheme_value port, d = scheme_false();
    CHECK_EQ_INT(scheme_open_input_utf8(gc, (const uint8_t *)text,
                                        strlen(text), &port),
                 SCHEME_OK);
    CHECK_EQ_INT(scheme_read(gc, port, NULL, &d, NULL), SCHEME_OK);
    return d;
}

static void check_written(int line, scheme_value v, scheme_write_style style,
                          const char *expected)
{
    scheme_value out;
    SCHEME_GC_PROTECT(gc, v);
    CHECK_EQ_INT(scheme_open_output_string(gc, &out), SCHEME_OK);
    SCHEME_GC_UNPROTECT(gc, v);
    scheme_status s = scheme_write(gc, v, out, style);
    const scheme__port *p = scheme__port_of(out);
    check_count++;
    if (s != SCHEME_OK || p->len != strlen(expected)
        || (p->len > 0 && memcmp(p->buffer, expected, p->len) != 0)) {
        check_failures++;
        fprintf(stderr, "%s:%d: FAILED: status %d, written \"%.*s\", "
                "expected \"%s\"\n", __FILE__, line, (int)s, (int)p->len,
                (const char *)p->buffer, expected);
    }
}

#define WRITES(v, expected) \
    check_written(__LINE__, v, SCHEME_WRITE, expected)
#define DISPLAYS(v, expected) \
    check_written(__LINE__, v, SCHEME_DISPLAY, expected)

/* The text read and written in every style. */
static void check_styles(int line, const char *text, const char *write,
                         const char *shared, const char *simple,
                         const char *display)
{
    scheme_value d = parse(text);
    SCHEME_GC_PROTECT(gc, d);
    check_written(line, d, SCHEME_WRITE, write);
    check_written(line, d, SCHEME_WRITE_SHARED, shared);
    if (simple != NULL)
        check_written(line, d, SCHEME_WRITE_SIMPLE, simple);
    check_written(line, d, SCHEME_DISPLAY, display);
    SCHEME_GC_UNPROTECT(gc, d);
}

#define STYLES(text, write, shared, simple, display) \
    check_styles(__LINE__, text, write, shared, simple, display)

static scheme_value string(const char *s)
{
    scheme_value v = scheme_false();
    CHECK(scheme_make_string_utf8(gc, (const uint8_t *)s, strlen(s), &v));
    return v;
}

static scheme_value symbol(const char *s)
{
    scheme_value v = scheme_false();
    CHECK(scheme_intern_utf8(gc, (const uint8_t *)s, strlen(s), &v));
    return v;
}

static void test_atoms(void)
{
    WRITES(scheme_make_fixnum(-12), "-12");
    WRITES(parse("123456789012345678901234567890"),
           "123456789012345678901234567890");
    WRITES(parse("6/4"), "3/2");
    WRITES(parse("-0.0"), "-0.0");
    WRITES(parse("1.5e300"), "1.5e300");
    WRITES(parse("-inf.0"), "-inf.0");
    WRITES(parse("+i"), "0+1i");
    WRITES(scheme_true(), "#t");
    WRITES(scheme_false(), "#f");
    WRITES(scheme_empty_list(), "()");
    WRITES(scheme_eof(), "#<eof>");
    WRITES(scheme_unspecified(), "#<unspecified>");

    scheme_value port;
    CHECK_EQ_INT(scheme_open_output_string(gc, &port), SCHEME_OK);
    WRITES(port, "#<port>");

    scheme_value bv;
    CHECK(scheme_make_bytevector(gc, 0, 0, &bv));
    WRITES(bv, "#u8()");
    CHECK(scheme_make_bytevector(gc, 3, 255, &bv));
    scheme_bytevector_u8_set(bv, 1, 0);
    WRITES(bv, "#u8(255 0 255)");
    DISPLAYS(bv, "#u8(255 0 255)");

    scheme_value v;
    CHECK(scheme_make_vector(gc, 0, scheme_false(), &v));
    WRITES(v, "#()");
}

static void test_chars(void)
{
    static const struct {
        unicode_codepoint cp;
        const char *written;
    } cases[] = {
        { 'a', "#\\a" },        { ' ', "#\\space" },
        { '\n', "#\\newline" }, { '\t', "#\\tab" },
        { '\r', "#\\return" },  { 0, "#\\null" },
        { 7, "#\\alarm" },      { 8, "#\\backspace" },
        { 0x1B, "#\\escape" },  { 0x7F, "#\\delete" },
        { 1, "#\\x1" },         { 0x1F, "#\\x1f" },
        { 0x85, "#\\x85" },     { 0x3BB, "#\\\xCE\xBB" },
        { '(', "#\\(" },        { '#', "#\\#" },
        { 0x1F600, "#\\\xF0\x9F\x98\x80" },
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(*cases); i++)
        WRITES(scheme_make_char(cases[i].cp), cases[i].written);
    DISPLAYS(scheme_make_char('a'), "a");
    DISPLAYS(scheme_make_char('\n'), "\n");
    DISPLAYS(scheme_make_char(0x3BB), "\xCE\xBB");
}

static void test_strings(void)
{
    WRITES(string(""), "\"\"");
    WRITES(string("abc"), "\"abc\"");
    WRITES(string("a\"b\\c"), "\"a\\\"b\\\\c\"");
    WRITES(string("\n\t\r\a\b"), "\"\\n\\t\\r\\a\\b\"");
    WRITES(string("\x01\x1f\x7f"), "\"\\x1;\\x1f;\\x7f;\"");
    WRITES(string("\xC2\x85\xCE\xBB"), "\"\\x85;\xCE\xBB\"");
    DISPLAYS(string("a\"b\\c\n"), "a\"b\\c\n");
}

static void test_symbols(void)
{
    WRITES(symbol("abc"), "abc");
    WRITES(symbol("+"), "+");
    WRITES(symbol("..."), "...");
    WRITES(symbol("->x"), "->x");
    WRITES(symbol("\xCE\xBB"), "\xCE\xBB");
    WRITES(symbol(""), "||");
    WRITES(symbol("a b"), "|a b|");
    WRITES(symbol("1"), "|1|");
    WRITES(symbol("+1"), "|+1|");
    WRITES(symbol("+i"), "|+i|");
    WRITES(symbol("-inf.0"), "|-inf.0|");
    WRITES(symbol("+nan.0"), "|+nan.0|");
    WRITES(symbol("+NaN.0"), "|+NaN.0|");
    WRITES(symbol("+nan.0abc"), "+nan.0abc");
    WRITES(symbol("+a"), "+a");
    WRITES(symbol("."), "|.|");
    WRITES(symbol("#a"), "|#a|");
    WRITES(symbol("a|b"), "|a\\|b|");
    WRITES(symbol("a\\b"), "|a\\\\b|");
    WRITES(symbol("a\tb"), "|a\\x9;b|");
    WRITES(symbol("("), "|(|");
    DISPLAYS(symbol("a b"), "a b");
    DISPLAYS(symbol(""), "");
}

static void test_compound(void)
{
    STYLES("(1 \"a\" #\\b c)", "(1 \"a\" #\\b c)", "(1 \"a\" #\\b c)",
           "(1 \"a\" #\\b c)", "(1 a b c)");
    STYLES("(a . b)", "(a . b)", "(a . b)", "(a . b)", "(a . b)");
    STYLES("(a b . c)", "(a b . c)", "(a b . c)", "(a b . c)", "(a b . c)");
    STYLES("((a) (b . c) ())", "((a) (b . c) ())", "((a) (b . c) ())",
           "((a) (b . c) ())", "((a) (b . c) ())");
    STYLES("#(1 #(2) (3 . #()))", "#(1 #(2) (3 . #()))",
           "#(1 #(2) (3 . #()))", "#(1 #(2) (3 . #()))",
           "#(1 #(2) (3 . #()))");
    STYLES("'(quote x)", "(quote (quote x))", "(quote (quote x))",
           "(quote (quote x))", "(quote (quote x))");
    STYLES("(#u8(1) \"s\")", "(#u8(1) \"s\")", "(#u8(1) \"s\")",
           "(#u8(1) \"s\")", "(#u8(1) s)");
}

static void test_sharing(void)
{
    /* Shared but acyclic: labels only with write-shared. */
    STYLES("(#0=(a) #0#)", "((a) (a))", "(#0=(a) #0#)", "((a) (a))",
           "((a) (a))");
    STYLES("(#0=#(a) #0# #0#)", "(#(a) #(a) #(a))", "(#0=#(a) #0# #0#)",
           "(#(a) #(a) #(a))", "(#(a) #(a) #(a))");
    STYLES("(x . #0=(y)) ", "(x y)", "(x y)", "(x y)", "(x y)");
    STYLES("(#0=(y) x . #0#)", "((y) x y)", "(#0=(y) x . #0#)",
           "((y) x y)", "((y) x y)");
    /* Strings and empty vectors are never labeled. */
    STYLES("(#0=\"s\" #0# #1=#() #1#)", "(\"s\" \"s\" #() #())",
           "(\"s\" \"s\" #() #())", "(\"s\" \"s\" #() #())",
           "(s s #() #())");
    STYLES("(#1=(b) #0=(a #1#) #0#)", "((b) (a (b)) (a (b)))",
           "(#0=(b) #1=(a #0#) #1#)", "((b) (a (b)) (a (b)))",
           "((b) (a (b)) (a (b)))");
}

static void test_cycles(void)
{
    STYLES("#0=(1 2 . #0#)", "#0=(1 2 . #0#)", "#0=(1 2 . #0#)", NULL,
           "#0=(1 2 . #0#)");
    STYLES("#0=(#0#)", "#0=(#0#)", "#0=(#0#)", NULL, "#0=(#0#)");
    STYLES("#0=#(#0# 1)", "#0=#(#0# 1)", "#0=#(#0# 1)", NULL,
           "#0=#(#0# 1)");
    STYLES("(1 . #0=(2 . #0#))", "(1 . #0=(2 . #0#))", "(1 . #0=(2 . #0#))",
           NULL, "(1 . #0=(2 . #0#))");
    STYLES("#0=(\"s\" . #0#)", "#0=(\"s\" . #0#)", "#0=(\"s\" . #0#)", NULL,
           "#0=(s . #0#)");
    /* Only the part that closes the cycle is labeled by write. */
    STYLES("(#0=(a) #1=(b . #1#) #0#)", "((a) #0=(b . #0#) (a))",
           "(#0=(a) #1=(b . #1#) #0#)", NULL, "((a) #0=(b . #0#) (a))");
    STYLES("#0=(#1=(#0# #1#))", "#0=(#1=(#0# #1#))", "#0=(#1=(#0# #1#))",
           NULL, "#0=(#1=(#0# #1#))");
    STYLES("#0=#(#1=(#0#) #1#)", "#0=#((#0#) (#0#))", "#0=#(#1=(#0#) #1#)",
           NULL, "#0=#((#0#) (#0#))");
    STYLES("#0=('#0#)", "#0=((quote #0#))", "#0=((quote #0#))", NULL,
           "#0=((quote #0#))");
}

static void test_ports(void)
{
    scheme_value in, bout, out;
    CHECK_EQ_INT(scheme_open_input_utf8(gc, (const uint8_t *)"x", 1, &in),
                 SCHEME_OK);
    SCHEME_GC_PROTECT(gc, in);
    CHECK_EQ_INT(scheme_write(gc, scheme_true(), in, SCHEME_WRITE),
                 SCHEME_ERROR_WRONG_TYPE);
    CHECK_EQ_INT(scheme_write(gc, scheme_true(), scheme_false(),
                              SCHEME_WRITE),
                 SCHEME_ERROR_WRONG_TYPE);
    CHECK_EQ_INT(scheme_open_output_bytevector(gc, &bout), SCHEME_OK);
    CHECK_EQ_INT(scheme_write(gc, scheme_true(), bout, SCHEME_DISPLAY),
                 SCHEME_ERROR_WRONG_TYPE);
    CHECK_EQ_INT(scheme_open_output_string(gc, &out), SCHEME_OK);
    scheme_close_port(gc, out);
    CHECK_EQ_INT(scheme_write(gc, scheme_true(), out, SCHEME_WRITE),
                 SCHEME_ERROR_CLOSED_PORT);
    SCHEME_GC_UNPROTECT(gc, in);
}

/* Written data read back give the same written form. */
static void test_round_trip(void)
{
    static const char *texts[] = {
        "(a \"b\\nc\" #\\x7 |x y| 1/3 -2.5e-10 #u8(1 2) #(#t #f) ())",
        "#0=(a #1=#(b #0# #1#) . #0#)",
        "(#0=(1 . 2) #1=\"q\" #0# #1# |\\x0;| \"\\x1f;\")",
        "(1+2i -inf.0 +nan.0 123456789012345678901234567890)",
    };
    for (size_t i = 0; i < sizeof(texts) / sizeof(*texts); i++) {
        scheme_value d = parse(texts[i]);
        scheme_value out;
        SCHEME_GC_PROTECT(gc, d);
        CHECK_EQ_INT(scheme_open_output_string(gc, &out), SCHEME_OK);
        SCHEME_GC_PROTECT(gc, out);
        CHECK_EQ_INT(scheme_write(gc, d, out, SCHEME_WRITE_SHARED),
                     SCHEME_OK);
        const scheme__port *p = scheme__port_of(out);
        char *first = malloc(p->len + 1);
        memcpy(first, p->buffer, p->len);
        first[p->len] = '\0';
        scheme_value again = parse(first);
        check_written(__LINE__, again, SCHEME_WRITE_SHARED, first);
        free(first);
        SCHEME_GC_UNPROTECT(gc, out);
        SCHEME_GC_UNPROTECT(gc, d);
    }
}

/* Long output passes through the port's buffer in pieces. */
static void test_long_output(void)
{
    /* Pieces larger than the printer's buffer. */
    char name[2001];
    memset(name, 'x', 2000);
    name[2000] = '\0';
    WRITES(symbol(name), name);
    char digits[1002];
    digits[0] = '1';
    memset(digits + 1, '0', 1000);
    digits[1001] = '\0';
    WRITES(parse(digits), digits);

    enum { N = 100000 };
    scheme_value l = scheme_empty_list();
    scheme_value s = string("\xCE\xBB\"");
    SCHEME_GC_PROTECT(gc, l);
    SCHEME_GC_PROTECT(gc, s);
    for (int i = 0; i < N; i++)
        CHECK(scheme_make_pair(gc, s, l, &l));
    scheme_value out;
    CHECK_EQ_INT(scheme_open_output_string(gc, &out), SCHEME_OK);
    CHECK_EQ_INT(scheme_write(gc, l, out, SCHEME_WRITE), SCHEME_OK);
    const scheme__port *p = scheme__port_of(out);
    CHECK_EQ_INT(p->len, 1 + N * 7);
    CHECK(memcmp(p->buffer, "(\"\xCE\xBB\\\"\" ", 7) == 0);
    CHECK(memcmp(p->buffer + p->len - 6, "\xCE\xBB\\\"\")", 6) == 0);

    /* Every element shared: one label each with write-shared. */
    CHECK_EQ_INT(scheme_open_output_string(gc, &out), SCHEME_OK);
    scheme_value pair;
    CHECK(scheme_make_pair(gc, l, l, &pair));
    CHECK_EQ_INT(scheme_write(gc, pair, out, SCHEME_WRITE_SHARED),
                 SCHEME_OK);
    p = scheme__port_of(out);
    CHECK(memcmp(p->buffer, "(#0=(", 5) == 0);
    CHECK(memcmp(p->buffer + p->len - 7, " . #0#)", 7) == 0);
    SCHEME_GC_UNPROTECT(gc, s);
    SCHEME_GC_UNPROTECT(gc, l);
}

int main(void)
{
    gc = scheme_gc_new();
    test_atoms();
    test_chars();
    test_strings();
    test_symbols();
    test_compound();
    test_sharing();
    test_cycles();
    test_ports();
    test_round_trip();
    test_long_output();
    scheme_gc_free(gc);
    return CHECK_DONE();
}
