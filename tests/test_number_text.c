#include "check.h"
#include "number_text.h"

#include <float.h>
#include <math.h>
#include <stdlib.h>

static scheme_gc *gc;

static scheme_status parse(const char *s, int radix, scheme_value *out)
{
    return scheme_number_from_utf8(gc, (const uint8_t *)s, strlen(s), radix,
                                   out);
}

/* Counts a check and reports a failure at the caller's line. */
static void record(int line, bool ok, const char *what, const char *got,
                   const char *expected)
{
    check_count++;
    if (!ok) {
        check_failures++;
        fprintf(stderr, "%s:%d: FAILED: %s gave \"%s\", expected \"%s\"\n",
                __FILE__, line, what, got, expected);
    }
}

static void check_round(int line, const char *input, int radix,
                        const char *expected)
{
    scheme_value v = scheme_false();
    scheme_status s = parse(input, radix, &v);
    if (s != SCHEME_OK || !scheme_is_number(v)) {
        record(line, false, input, s != SCHEME_OK ? "error" : "#f",
               expected);
        return;
    }
    char *text = NULL;
    size_t len = 0;
    s = scheme_number_to_ascii(gc, v, radix, &text, &len);
    record(line, s == SCHEME_OK && strlen(text) == len
                     && strcmp(text, expected) == 0,
           input, s == SCHEME_OK ? text : "error", expected);
    free(text);
}

/* Reads input in radix 10 and writes it back. */
#define CHECK_READ(input, expected) check_round(__LINE__, input, 10, expected)

#define CHECK_READ_RADIX(input, radix, expected)                           \
    check_round(__LINE__, input, radix, expected)

static void check_not_number(int line, const char *input)
{
    scheme_value v = scheme_make_fixnum(0);
    scheme_status s = parse(input, 10, &v);
    record(line, s == SCHEME_OK && scheme_is_eq(v, scheme_false()), input,
           s != SCHEME_OK ? "error" : scheme_is_number(v) ? "a number" : "#f",
           "#f");
}

#define CHECK_NOT_NUMBER(input) check_not_number(__LINE__, input)

static void test_integers(void)
{
    CHECK_READ("0", "0");
    CHECK_READ("-17", "-17");
    CHECK_READ("+17", "17");
    CHECK_READ("007", "7");
    CHECK_READ("4611686018427387903", "4611686018427387903");
    CHECK_READ("4611686018427387904", "4611686018427387904");
    CHECK_READ("-4611686018427387905", "-4611686018427387905");
    CHECK_READ("123456789012345678901234567890",
               "123456789012345678901234567890");
    CHECK_READ("#x-1F", "-31");
    CHECK_READ("#XfF", "255");
    CHECK_READ("#b101", "5");
    CHECK_READ("#o777", "511");
    CHECK_READ("#d10", "10");
    CHECK_READ("#x#e1a", "26");
    CHECK_READ("#e#x1a", "26");
    CHECK_READ("#x1e5", "485");
}

static void test_rationals(void)
{
    CHECK_READ("-1/2", "-1/2");
    CHECK_READ("6/4", "3/2");
    CHECK_READ("4/2", "2");
    CHECK_READ("0/5", "0");
    CHECK_READ("#xff/a", "51/2");
    CHECK_READ("1/123456789012345678901234567890",
               "1/123456789012345678901234567890");
    CHECK_READ("#i1/3", "0.3333333333333333");
    CHECK_READ("#i-1/3", "-0.3333333333333333");
    CHECK_READ("#i3", "3.0");
    CHECK_READ("#e1.5", "3/2");
    CHECK_READ("#e-1.2e-3", "-3/2500");
    CHECK_READ("#e1e3", "1000");
    CHECK_READ("#e0.000", "0");
}

static void test_decimals(void)
{
    CHECK_READ("1.5", "1.5");
    CHECK_READ("1e3", "1000.0");
    CHECK_READ("1E3", "1000.0");
    CHECK_READ(".5", "0.5");
    CHECK_READ("-.5", "-0.5");
    CHECK_READ("1.", "1.0");
    CHECK_READ("1.e2", "100.0");
    CHECK_READ("-0.0", "-0.0");
    CHECK_READ("0e0", "0.0");
    CHECK_READ("0.1", "0.1");
    CHECK_READ("0.30000000000000004", "0.30000000000000004");
    CHECK_READ("123.456e5", "12345600.0");
    CHECK_READ("-2.5e-3", "-0.0025");
    CHECK_READ("1e20", "100000000000000000000.0");
    CHECK_READ("1e21", "1e21");
    CHECK_READ("1.5e300", "1.5e300");
    CHECK_READ("1e-7", "0.0000001");
    CHECK_READ("1.25e-8", "1.25e-8");
    CHECK_READ("5e-324", "5e-324");
    CHECK_READ("2e-324", "0.0");
    CHECK_READ("3e-324", "5e-324");
    CHECK_READ("1.7976931348623157e308", "1.7976931348623157e308");
    CHECK_READ("1.7976931348623159e308", "+inf.0");
    CHECK_READ("9007199254740993", "9007199254740993");
    CHECK_READ("9007199254740993.0", "9007199254740992.0");
    CHECK_READ("1e400", "+inf.0");
    CHECK_READ("-1e400", "-inf.0");
    CHECK_READ("1e-400", "0.0");
    CHECK_READ("-1e-400", "-0.0");
    CHECK_READ("0e999999999999", "0.0");
    CHECK_READ("1e999999999999", "+inf.0");
    CHECK_READ("0.000000000000000000000000000001e330", "1e300");
    CHECK_READ("+inf.0", "+inf.0");
    CHECK_READ("-INF.0", "-inf.0");
    CHECK_READ("+nan.0", "+nan.0");
    CHECK_READ("-nan.0", "+nan.0");
}

static void test_complex(void)
{
    CHECK_READ("1+2i", "1+2i");
    CHECK_READ("1-2i", "1-2i");
    CHECK_READ("+i", "0+1i");
    CHECK_READ("-I", "0-1i");
    CHECK_READ("1+i", "1+1i");
    CHECK_READ("1-i", "1-1i");
    CHECK_READ("+2i", "0+2i");
    CHECK_READ("-1/2i", "0-1/2i");
    CHECK_READ("1+0i", "1");
    CHECK_READ("1.0+0i", "1.0");
    CHECK_READ("1+0.0i", "1.0+0.0i");
    CHECK_READ("1.5+2i", "1.5+2.0i");
    CHECK_READ("1.5-inf.0i", "1.5-inf.0i");
    CHECK_READ("+inf.0i", "0.0+inf.0i");
    CHECK_READ("-nan.0+nan.0i", "+nan.0+nan.0i");
    CHECK_READ("#e1.5+2.5i", "3/2+5/2i");
    CHECK_READ("#i1+i", "1.0+1.0i");
    CHECK_READ("#x10+ai", "16+10i");
    CHECK_READ("1@0", "1");
    CHECK_READ("-2@0", "-2");
    CHECK_READ("1.0@0", "1.0");
    CHECK_READ("#e1@0.0", "1");

    scheme_value z = scheme_false();
    CHECK(parse("#e2@1", 10, &z) == SCHEME_OK);
    CHECK(scheme_is_compnum(z) && scheme_is_exact(z));
}

static void test_not_numbers(void)
{
    static const char *const inputs[] = {
        "", "+", "-", ".", "..", "+.", "abc", "1/", "/2", "1/0", "#i1/0",
        "1.2.3", "#e", "#e#e1", "#x#b1", "#x1.5", "#b2", "#o8", "1e",
        "1e+", "1+2", "i", "1i", "2i", "++1", "+-1", "#e+inf.0", "#e+nan.0",
        "1@", "@1", "1@2@3", "#q1", "1 ", " 1", "+inf.0x", "+inf.1",
        "-nan", "inf.0", "1+2i3", "1+2ii", "1/2/3", "1/2.5", "1.5/2",
        "\xce\xb5", "1\xce\xb5", "#", "#x", "1#", "e1", "1+e1i",
    };
    for (size_t i = 0; i < sizeof(inputs) / sizeof(*inputs); i++)
        CHECK_NOT_NUMBER(inputs[i]);
}

static void test_radix(void)
{
    CHECK_READ_RADIX("ff", 16, "ff");
    CHECK_READ_RADIX("#d10", 16, "a");
    CHECK_READ_RADIX("-11111111", 2, "-11111111");
    CHECK_READ_RADIX("10000000000000000000000000", 16,
                     "10000000000000000000000000");
    CHECK_READ_RADIX("1/11", 2, "1/11");
    CHECK_READ_RADIX("-77/10", 8, "-77/10");
    CHECK_READ_RADIX("a+bi", 16, "a+bi");

    scheme_value v = scheme_false();
    CHECK(parse("1", 3, &v) == SCHEME_ERROR_OUT_OF_RANGE);
    CHECK(parse("1.5", 10, &v) == SCHEME_OK);
    char *text = NULL;
    size_t len;
    CHECK(scheme_number_to_ascii(gc, v, 2, &text, &len)
          == SCHEME_ERROR_RESTRICTION);
    CHECK(scheme_number_to_ascii(gc, scheme_make_fixnum(1), 7, &text, &len)
          == SCHEME_ERROR_OUT_OF_RANGE);
    CHECK(scheme_number_to_ascii(gc, scheme_true(), 10, &text, &len)
          == SCHEME_ERROR_WRONG_TYPE);
    CHECK(text == NULL);
    CHECK(parse("#e1e10001", 10, &v) == SCHEME_ERROR_RESTRICTION);
    CHECK(parse("#e1e-10001", 10, &v) == SCHEME_ERROR_RESTRICTION);
    CHECK(parse("#e1e10000", 10, &v) == SCHEME_OK);
    CHECK(parse("#e1e300", 10, &v) == SCHEME_OK);
    CHECK(scheme_is_bignum(v));

    /* Text that is no number gives #f before any part is computed. */
    CHECK(parse("#e1e9999 x", 10, &v) == SCHEME_OK);
    CHECK(scheme_is_false(v));
    CHECK(parse("#e1e9999+1/0i", 10, &v) == SCHEME_OK);
    CHECK(scheme_is_false(v));
    CHECK(parse("#e1e99999 x", 10, &v) == SCHEME_OK);
    CHECK(scheme_is_false(v));
    CHECK(parse("1/0", 10, &v) == SCHEME_OK);
    CHECK(scheme_is_false(v));
    CHECK(parse("1/00+2i", 10, &v) == SCHEME_OK);
    CHECK(scheme_is_false(v));
    CHECK(parse("#e1e99999+2i", 10, &v) == SCHEME_ERROR_RESTRICTION);
}

static uint64_t next_random(uint64_t *state)
{
    *state ^= *state << 13;
    *state ^= *state >> 7;
    *state ^= *state << 17;
    return *state;
}

/* The significant digits of a written decimal, without leading zeros. */
static void significant_digits(const char *s, char *out)
{
    size_t n = 0;
    for (; *s != '\0' && *s != 'e'; s++) {
        if (*s >= '0' && *s <= '9' && (n > 0 || *s != '0'))
            out[n++] = *s;
    }
    while (n > 1 && out[n - 1] == '0')
        n--;
    out[n] = '\0';
}

/*
 * Every finite double must be written with the fewest digits that read back
 * as it, and those digits must be the nearest ones, as the C library writes
 * them with that precision.
 */
static void test_shortest_output(void)
{
    uint64_t state = 0x9e3779b97f4a7c15u;
    int tested = 0, failures = 0;
    while (tested < 20000) {
        uint64_t bits = next_random(&state);
        if (tested < 2000)
            bits &= 0x800fffffffffffffu | (uint64_t)(tested % 3) << 52;
        double x;
        memcpy(&x, &bits, sizeof(x));
        if (!isfinite(x) || x == 0.0)
            continue;
        tested++;

        scheme_value f = scheme_false();
        CHECK(scheme_make_flonum(gc, x, &f));
        char *text = NULL;
        size_t len;
        if (scheme_number_to_ascii(gc, f, 10, &text, &len) != SCHEME_OK) {
            failures++;
            continue;
        }
        char expected[40], got[40], buf[40];
        int p;
        for (p = 1; p <= 17; p++) {
            snprintf(buf, sizeof(buf), "%.*e", p - 1, x);
            if (strtod(buf, NULL) == x)
                break;
        }
        significant_digits(buf, expected);
        significant_digits(text, got);
        bool ok = strtod(text, NULL) == x && strcmp(got, expected) == 0;

        scheme_value back = scheme_false();
        ok = ok && parse(text, 10, &back) == SCHEME_OK
             && scheme_is_flonum(back) && scheme_flonum_value(back) == x;
        if (!ok && failures++ < 5)
            fprintf(stderr, "%a written as %s, expected digits %s\n", x,
                    text, expected);
        free(text);
    }
    CHECK_EQ_INT(failures, 0);
}

/* Reading must round correctly, as the C library does. */
static void test_reading_against_strtod(void)
{
    uint64_t state = 0x2545f4914f6cdd1du;
    int failures = 0;
    for (int i = 0; i < 20000; i++) {
        char buf[80];
        size_t n = 0;
        int digits = 1 + (int)(next_random(&state) % 25);
        int dot = (int)(next_random(&state) % (unsigned)(digits + 1));
        if (next_random(&state) % 2)
            buf[n++] = '-';
        for (int d = 0; d < digits; d++) {
            if (d == dot)
                buf[n++] = '.';
            buf[n++] = (char)('0' + next_random(&state) % 10);
        }
        int exponent = (int)(next_random(&state) % 700) - 360;
        snprintf(buf + n, sizeof(buf) - n, "e%d", exponent);

        scheme_value v = scheme_false();
        double expected = strtod(buf, NULL);
        bool ok = parse(buf, 10, &v) == SCHEME_OK && scheme_is_flonum(v)
                  && memcmp(&(double){ scheme_flonum_value(v) }, &expected,
                            sizeof(double))
                         == 0;
        if (!ok && failures++ < 5)
            fprintf(stderr, "%s read wrongly\n", buf);
    }
    CHECK_EQ_INT(failures, 0);
}

int main(void)
{
    gc = scheme_gc_new();
    test_integers();
    test_rationals();
    test_decimals();
    test_complex();
    test_not_numbers();
    test_radix();
    test_shortest_output();
    test_reading_against_strtod();
    scheme_gc_free(gc);
    return CHECK_DONE();
}
