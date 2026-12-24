#include "check.h"
#include "arith.h"
#include "number_text.h"

#include <math.h>
#include <stdlib.h>

#define PI 3.141592653589793

typedef scheme_status unary_fn(scheme_gc *, scheme_value, scheme_value *);
typedef scheme_status binary_fn(scheme_gc *, scheme_value, scheme_value,
                                scheme_value *);
typedef scheme_status pair_fn(scheme_gc *, scheme_value, scheme_value,
                              scheme_value *, scheme_value *);

static scheme_gc *gc;

static scheme_value num(const char *s)
{
    scheme_value v = scheme_false();
    if (scheme_number_from_utf8(gc, (const uint8_t *)s, strlen(s), 10, &v)
            != SCHEME_OK
        || !scheme_is_number(v)) {
        fprintf(stderr, "bad test number %s\n", s);
        exit(1);
    }
    return v;
}

/* The written form of v, valid until the next call. */
static const char *show(scheme_value v)
{
    static char buf[256];
    char *text = NULL;
    size_t len;
    if (!scheme_is_number(v))
        return "not a number";
    if (scheme_number_to_ascii(gc, v, 10, &text, &len) != SCHEME_OK)
        return "unwritable";
    snprintf(buf, sizeof(buf), "%s", text);
    free(text);
    return buf;
}

static const char *status_name(scheme_status s)
{
    switch (s) {
    case SCHEME_OK:
        return "ok";
    case SCHEME_ERROR_OUT_OF_MEMORY:
        return "out of memory";
    case SCHEME_ERROR_WRONG_TYPE:
        return "wrong type";
    case SCHEME_ERROR_OUT_OF_RANGE:
        return "out of range";
    case SCHEME_ERROR_DIVISION_BY_ZERO:
        return "division by zero";
    case SCHEME_ERROR_RESTRICTION:
        return "restriction";
    case SCHEME_ERROR_FILE:
        return "file";
    case SCHEME_ERROR_IO:
        return "io";
    case SCHEME_ERROR_CLOSED_PORT:
        return "closed port";
    case SCHEME_ERROR_READ:
        return "read";
    case SCHEME_ERROR_IMMUTABLE:
        return "immutable";
    case SCHEME_ERROR_SYNTAX:
        return "syntax";
    case SCHEME_ERROR_UNCAUGHT:
        return "uncaught";
    case SCHEME_EXIT:
        return "exit";
    }
    return "?";
}

static void record(int line, bool ok, const char *what, const char *got,
                   const char *expected)
{
    check_count++;
    if (!ok) {
        check_failures++;
        fprintf(stderr, "%s:%d: FAILED: %s gave %s, expected %s\n", __FILE__,
                line, what, got, expected);
    }
}

static void check_result(int line, const char *what, scheme_status s,
                         scheme_value v, const char *expected)
{
    if (s != SCHEME_OK) {
        record(line, false, what, status_name(s), expected);
        return;
    }
    const char *text = show(v);
    record(line, strcmp(text, expected) == 0, what, text, expected);
}

static void check_unary(int line, const char *name, unary_fn *fn,
                        const char *a, const char *expected)
{
    scheme_value x = num(a), r = scheme_false();
    SCHEME_GC_PROTECT(gc, x);
    scheme_status s = fn(gc, x, &r);
    check_result(line, name, s, r, expected);
    SCHEME_GC_UNPROTECT(gc, x);
}

static void check_binary(int line, const char *name, binary_fn *fn,
                         const char *a, const char *b, const char *expected)
{
    scheme_value args[2] = { num(a), scheme_false() };
    SCHEME_GC_PROTECT_ARRAY(gc, args);
    args[1] = num(b);
    scheme_value r = scheme_false();
    scheme_status s = fn(gc, args[0], args[1], &r);
    check_result(line, name, s, r, expected);
    SCHEME_GC_UNPROTECT(gc, args);
}

static void check_binary_status(int line, const char *name, binary_fn *fn,
                                scheme_value a, scheme_value b,
                                scheme_status expected)
{
    scheme_value r = scheme_make_fixnum(42);
    scheme_status s = fn(gc, a, b, &r);
    record(line, s == expected && scheme_is_eq(r, scheme_make_fixnum(42)),
           name, status_name(s), status_name(expected));
}

static void check_pair(int line, const char *name, pair_fn *fn, const char *a,
                       const char *b, const char *first, const char *second)
{
    scheme_value args[2] = { num(a), scheme_false() };
    SCHEME_GC_PROTECT_ARRAY(gc, args);
    args[1] = num(b);
    scheme_value r[2] = { scheme_false(), scheme_false() };
    SCHEME_GC_PROTECT_ARRAY(gc, r);
    scheme_status s = fn(gc, args[0], args[1], &r[0], &r[1]);
    check_result(line, name, s, r[0], first);
    check_result(line, name, s, r[1], second);
    SCHEME_GC_UNPROTECT(gc, r);
    SCHEME_GC_UNPROTECT(gc, args);
}

#define CHECK_UNARY(fn, a, expected)                                       \
    check_unary(__LINE__, #fn, fn, a, expected)
#define CHECK_BINARY(fn, a, b, expected)                                   \
    check_binary(__LINE__, #fn, fn, a, b, expected)
#define CHECK_BINARY_STATUS(fn, a, b, expected)                            \
    check_binary_status(__LINE__, #fn, fn, a, b, expected)
#define CHECK_PAIR(fn, a, b, first, second)                                \
    check_pair(__LINE__, #fn, fn, a, b, first, second)

static scheme_status exact_integer_sqrt(scheme_gc *g, scheme_value k,
                                        scheme_value unused,
                                        scheme_value *root, scheme_value *rest)
{
    (void)unused;
    return scheme_exact_integer_sqrt(g, k, root, rest);
}

static void test_add_subtract(void)
{
    CHECK_BINARY(scheme_add, "1", "2", "3");
    CHECK_BINARY(scheme_add, "1/2", "1/3", "5/6");
    CHECK_BINARY(scheme_add, "1/2", "1/2", "1");
    CHECK_BINARY(scheme_add, "4611686018427387903", "1",
                 "4611686018427387904");
    CHECK_BINARY(scheme_add, "4611686018427387904", "-1",
                 "4611686018427387903");
    CHECK_BINARY(scheme_add, "0.1", "0.2", "0.30000000000000004");
    CHECK_BINARY(scheme_add, "1", "0.5", "1.5");
    CHECK_BINARY(scheme_add, "1/3", "0.0", "0.3333333333333333");
    CHECK_BINARY(scheme_add, "1+2i", "3-2i", "4");
    CHECK_BINARY(scheme_add, "1+2i", "1.5", "2.5+2.0i");
    CHECK_BINARY(scheme_add, "+inf.0", "-inf.0", "+nan.0");
    CHECK_BINARY(scheme_subtract, "1/3", "1/3", "0");
    CHECK_BINARY(scheme_subtract, "-4611686018427387904", "1",
                 "-4611686018427387905");
    CHECK_BINARY(scheme_subtract, "1.5", "1+2i", "0.5-2.0i");
    CHECK_BINARY(scheme_subtract, "100000000000000000000",
                 "99999999999999999999", "1");

    CHECK_UNARY(scheme_negate, "5", "-5");
    CHECK_UNARY(scheme_negate, "0.0", "-0.0");
    CHECK_UNARY(scheme_negate, "-4611686018427387904", "4611686018427387904");
    CHECK_UNARY(scheme_negate, "-1/2", "1/2");
    CHECK_UNARY(scheme_negate, "1+2i", "-1-2i");
    CHECK_UNARY(scheme_negate, "1.0-0.0i", "-1.0+0.0i");
}

static void test_multiply_divide(void)
{
    CHECK_BINARY(scheme_multiply, "6", "7", "42");
    CHECK_BINARY(scheme_multiply, "0", "1.5", "0.0");
    CHECK_BINARY(scheme_multiply, "4611686018427387903",
                 "4611686018427387903",
                 "21267647932558653957237540927630737409");
    CHECK_BINARY(scheme_multiply, "-4611686018427387904", "-1",
                 "4611686018427387904");
    CHECK_BINARY(scheme_multiply, "2/3", "3/2", "1");
    CHECK_BINARY(scheme_multiply, "1+2i", "3+4i", "-5+10i");
    CHECK_BINARY(scheme_multiply, "+i", "+i", "-1");
    CHECK_BINARY(scheme_multiply, "2", "1.0+2.0i", "2.0+4.0i");
    CHECK_BINARY(scheme_multiply, "1.0+2.0i", "3.0+4.0i", "-5.0+10.0i");
    CHECK_BINARY(scheme_multiply, "2", "1.0+inf.0i", "2.0+inf.0i");
    CHECK_UNARY(scheme_square, "-3/4", "9/16");
    CHECK_UNARY(scheme_square, "1+i", "0+2i");

    CHECK_BINARY(scheme_divide, "1", "3", "1/3");
    CHECK_BINARY(scheme_divide, "6", "-4", "-3/2");
    CHECK_BINARY(scheme_divide, "1/2", "1/4", "2");
    CHECK_BINARY(scheme_divide, "1", "0.0", "+inf.0");
    CHECK_BINARY(scheme_divide, "-1", "0.0", "-inf.0");
    CHECK_BINARY(scheme_divide, "0.0", "0.0", "+nan.0");
    CHECK_BINARY(scheme_divide, "1+2i", "3+4i", "11/25+2/25i");
    CHECK_BINARY(scheme_divide, "1", "+i", "0-1i");
    CHECK_BINARY(scheme_divide, "1+2i", "2", "1/2+1i");
    CHECK_BINARY(scheme_divide, "1.0+2.0i", "2", "0.5+1.0i");
    CHECK_BINARY(scheme_divide, "4.0+2.0i", "1.0+1.0i", "3.0-1.0i");
    CHECK_BINARY(scheme_divide, "4611686018427387904", "2",
                 "2305843009213693952");

    CHECK_BINARY_STATUS(scheme_divide, num("1"), scheme_make_fixnum(0),
                        SCHEME_ERROR_DIVISION_BY_ZERO);
    CHECK_BINARY_STATUS(scheme_divide, num("1.5"), scheme_make_fixnum(0),
                        SCHEME_ERROR_DIVISION_BY_ZERO);
    CHECK_BINARY_STATUS(scheme_divide, num("1+i"), scheme_make_fixnum(0),
                        SCHEME_ERROR_DIVISION_BY_ZERO);
    CHECK_BINARY_STATUS(scheme_add, scheme_make_fixnum(1), scheme_false(),
                        SCHEME_ERROR_WRONG_TYPE);
    CHECK_BINARY_STATUS(scheme_multiply, scheme_empty_list(),
                        scheme_make_fixnum(1), SCHEME_ERROR_WRONG_TYPE);
}

static void check_order(int line, const char *a, const char *b,
                        scheme_order expected)
{
    scheme_value args[2] = { num(a), scheme_false() };
    SCHEME_GC_PROTECT_ARRAY(gc, args);
    args[1] = num(b);
    scheme_order order = SCHEME_ORDER_UNORDERED;
    scheme_status s = scheme_compare(gc, args[0], args[1], &order);
    char got[16], want[16];
    snprintf(got, sizeof(got), "%d", s == SCHEME_OK ? (int)order : 99);
    snprintf(want, sizeof(want), "%d", (int)expected);
    record(line, s == SCHEME_OK && order == expected, a, got, want);
    SCHEME_GC_UNPROTECT(gc, args);
}

#define CHECK_ORDER(a, b, expected) check_order(__LINE__, a, b, expected)

static void check_equal(int line, const char *a, const char *b,
                        bool expected)
{
    scheme_value args[2] = { num(a), scheme_false() };
    SCHEME_GC_PROTECT_ARRAY(gc, args);
    args[1] = num(b);
    bool equal = !expected;
    scheme_status s = scheme_number_equal(gc, args[0], args[1], &equal);
    record(line, s == SCHEME_OK && equal == expected, a,
           equal ? "equal" : "different", expected ? "equal" : "different");
    SCHEME_GC_UNPROTECT(gc, args);
}

#define CHECK_EQUAL(a, b, expected) check_equal(__LINE__, a, b, expected)

static void test_compare(void)
{
    CHECK_ORDER("1", "2", SCHEME_ORDER_LESS);
    CHECK_ORDER("2", "2", SCHEME_ORDER_EQUAL);
    CHECK_ORDER("1/3", "1/4", SCHEME_ORDER_GREATER);
    CHECK_ORDER("-1/3", "1/4", SCHEME_ORDER_LESS);
    CHECK_ORDER("4611686018427387904", "4611686018427387903",
                SCHEME_ORDER_GREATER);
    CHECK_ORDER("-4611686018427387905", "-4611686018427387904",
                SCHEME_ORDER_LESS);
    CHECK_ORDER("100000000000000000000", "-100000000000000000000",
                SCHEME_ORDER_GREATER);
    CHECK_ORDER("100000000000000000000/3", "100000000000000000001/3",
                SCHEME_ORDER_LESS);
    /* Exact comparison keeps = transitive. */
    CHECK_ORDER("1/3", "0.3333333333333333", SCHEME_ORDER_GREATER);
    CHECK_ORDER("9007199254740993", "9007199254740992.0",
                SCHEME_ORDER_GREATER);
    CHECK_ORDER("9007199254740992.0", "9007199254740993",
                SCHEME_ORDER_LESS);
    CHECK_ORDER("1/2", "0.5", SCHEME_ORDER_EQUAL);
    CHECK_ORDER("1267650600228229401496703205376", "1.2676506002282294e30",
                SCHEME_ORDER_EQUAL);
    CHECK_ORDER("+inf.0", "1267650600228229401496703205376",
                SCHEME_ORDER_GREATER);
    CHECK_ORDER("-inf.0", "1/2", SCHEME_ORDER_LESS);
    CHECK_ORDER("1", "+inf.0", SCHEME_ORDER_LESS);
    CHECK_ORDER("+nan.0", "1", SCHEME_ORDER_UNORDERED);
    CHECK_ORDER("1/2", "+nan.0", SCHEME_ORDER_UNORDERED);
    CHECK_ORDER("+nan.0", "+nan.0", SCHEME_ORDER_UNORDERED);
    CHECK_ORDER("0.0", "-0.0", SCHEME_ORDER_EQUAL);
    CHECK_ORDER("0", "-0.0", SCHEME_ORDER_EQUAL);

    CHECK_EQUAL("1+2i", "1.0+2.0i", true);
    CHECK_EQUAL("1.0+0.0i", "1", true);
    CHECK_EQUAL("1+2i", "1-2i", false);
    CHECK_EQUAL("1", "1+i", false);
    CHECK_EQUAL("+nan.0", "+nan.0", false);

    scheme_order order;
    CHECK(scheme_compare(gc, num("1+i"), scheme_make_fixnum(1), &order)
          == SCHEME_ERROR_WRONG_TYPE);
    bool equal;
    CHECK(scheme_number_equal(gc, scheme_true(), scheme_make_fixnum(1),
                              &equal)
          == SCHEME_ERROR_WRONG_TYPE);

    CHECK_BINARY(scheme_max, "1", "2", "2");
    CHECK_BINARY(scheme_max, "1", "2.0", "2.0");
    CHECK_BINARY(scheme_max, "3", "1.5", "3.0");
    CHECK_BINARY(scheme_min, "1/2", "1/3", "1/3");
    CHECK_BINARY(scheme_min, "-inf.0", "1", "-inf.0");
    CHECK_BINARY(scheme_max, "1", "+nan.0", "+nan.0");
    CHECK_BINARY(scheme_min, "+nan.0", "1", "+nan.0");
    CHECK_BINARY_STATUS(scheme_max, num("1+i"), scheme_make_fixnum(1),
                        SCHEME_ERROR_WRONG_TYPE);

    CHECK_UNARY(scheme_abs, "-7", "7");
    CHECK_UNARY(scheme_abs, "-1/2", "1/2");
    CHECK_UNARY(scheme_abs, "-0.0", "0.0");
    CHECK_UNARY(scheme_abs, "-inf.0", "+inf.0");
    CHECK_UNARY(scheme_abs, "-4611686018427387904", "4611686018427387904");
}

static void test_predicates(void)
{
    CHECK(scheme_is_integer(num("5")));
    CHECK(scheme_is_integer(num("2.0")));
    CHECK(scheme_is_integer(num("1267650600228229401496703205376")));
    CHECK(scheme_is_integer(num("1e300")));
    CHECK(!scheme_is_integer(num("2.5")));
    CHECK(!scheme_is_integer(num("1/2")));
    CHECK(!scheme_is_integer(num("+inf.0")));
    CHECK(!scheme_is_integer(num("+nan.0")));
    CHECK(!scheme_is_integer(num("2+0.0i")));
    CHECK(!scheme_is_integer(scheme_false()));
    CHECK(scheme_is_rational(num("0.5")));
    CHECK(scheme_is_rational(num("1/2")));
    CHECK(!scheme_is_rational(num("-inf.0")));
    CHECK(!scheme_is_rational(num("+nan.0")));
    CHECK(!scheme_is_rational(scheme_true()));

    CHECK(scheme_is_nan(num("+nan.0")));
    CHECK(scheme_is_nan(num("1+nan.0i")));
    CHECK(!scheme_is_nan(num("1/2")));
    CHECK(scheme_is_infinite(num("-inf.0")));
    CHECK(scheme_is_infinite(num("1-inf.0i")));
    CHECK(!scheme_is_infinite(num("+nan.0")));
    CHECK(scheme_is_finite(num("1e308")));
    CHECK(!scheme_is_finite(num("+nan.0")));
    CHECK(!scheme_is_finite(num("1+inf.0i")));

    CHECK(scheme_is_zero(num("0")));
    CHECK(scheme_is_zero(num("-0.0")));
    CHECK(scheme_is_zero(num("0.0+0.0i")));
    CHECK(!scheme_is_zero(num("0.0+1.0i")));
    CHECK(!scheme_is_zero(num("1/1267650600228229401496703205376")));
    CHECK(scheme_is_positive(num("1/2")));
    CHECK(scheme_is_positive(num("1267650600228229401496703205376")));
    CHECK(!scheme_is_positive(num("0")));
    CHECK(!scheme_is_positive(num("+nan.0")));
    CHECK(scheme_is_negative(num("-1e-300")));
    CHECK(scheme_is_negative(num("-1267650600228229401496703205376")));
    CHECK(!scheme_is_negative(num("-0.0")));
    CHECK(!scheme_is_negative(num("+nan.0")));

    CHECK(scheme_is_odd(num("3")));
    CHECK(scheme_is_odd(num("-3")));
    CHECK(scheme_is_odd(num("-3.0")));
    CHECK(scheme_is_odd(num("1267650600228229401496703205377")));
    CHECK(scheme_is_even(num("0")));
    CHECK(scheme_is_even(num("-4.0")));
    CHECK(scheme_is_even(num("1267650600228229401496703205376")));
    CHECK(scheme_is_even(num("1e300")));
}

static void test_integer_division(void)
{
    CHECK_PAIR(scheme_floor_divide, "5", "2", "2", "1");
    CHECK_PAIR(scheme_floor_divide, "-5", "2", "-3", "1");
    CHECK_PAIR(scheme_floor_divide, "5", "-2", "-3", "-1");
    CHECK_PAIR(scheme_floor_divide, "-5", "-2", "2", "-1");
    CHECK_PAIR(scheme_truncate_divide, "5", "2", "2", "1");
    CHECK_PAIR(scheme_truncate_divide, "-5", "2", "-2", "-1");
    CHECK_PAIR(scheme_truncate_divide, "5", "-2", "-2", "1");
    CHECK_PAIR(scheme_truncate_divide, "-5", "-2", "2", "-1");
    CHECK_PAIR(scheme_truncate_divide, "-5.0", "2", "-2.0", "-1.0");
    CHECK_PAIR(scheme_floor_divide, "-5.0", "2", "-3.0", "1.0");
    CHECK_PAIR(scheme_floor_divide, "7.0", "2", "3.0", "1.0");
    CHECK_PAIR(scheme_floor_divide, "6", "3", "2", "0");
    CHECK_PAIR(scheme_floor_divide, "-4611686018427387904", "-1",
               "4611686018427387904", "0");
    CHECK_PAIR(scheme_floor_divide, "-1267650600228229401496703205376", "3",
               "-422550200076076467165567735126", "2");
    CHECK_PAIR(scheme_truncate_divide, "-1267650600228229401496703205376",
               "3", "-422550200076076467165567735125", "-1");
    CHECK_PAIR(scheme_floor_divide, "7", "1267650600228229401496703205376",
               "0", "7");
    CHECK_PAIR(scheme_floor_divide, "-7", "1267650600228229401496703205376",
               "-1", "1267650600228229401496703205369");

    scheme_value q = scheme_false();
    CHECK(scheme_floor_divide(gc, num("7"), num("2"), &q, NULL) == SCHEME_OK);
    CHECK(scheme_is_eq(q, scheme_make_fixnum(3)));
    CHECK(scheme_truncate_divide(gc, num("7"), num("2"), NULL, &q)
          == SCHEME_OK);
    CHECK(scheme_is_eq(q, scheme_make_fixnum(1)));
    CHECK(scheme_floor_divide(gc, num("7"), scheme_make_fixnum(0), &q, NULL)
          == SCHEME_ERROR_DIVISION_BY_ZERO);
    CHECK(scheme_floor_divide(gc, num("7/2"), num("2"), &q, NULL)
          == SCHEME_ERROR_WRONG_TYPE);
    CHECK(scheme_truncate_divide(gc, num("7"), num("2.5"), &q, NULL)
          == SCHEME_ERROR_WRONG_TYPE);

    CHECK_BINARY(scheme_gcd, "32", "-36", "4");
    CHECK_BINARY(scheme_gcd, "0", "0", "0");
    CHECK_BINARY(scheme_gcd, "0", "-5", "5");
    CHECK_BINARY(scheme_gcd, "-4611686018427387904", "0",
                 "4611686018427387904");
    CHECK_BINARY(scheme_gcd, "1267650600228229401496703205376",
                 "3626777458843887524118528", "1208925819614629174706176");
    CHECK_BINARY(scheme_gcd, "32.0", "-36", "4.0");
    CHECK_BINARY(scheme_lcm, "32", "-36", "288");
    CHECK_BINARY(scheme_lcm, "32.0", "-36", "288.0");
    CHECK_BINARY(scheme_lcm, "0", "5", "0");
    CHECK_BINARY(scheme_lcm, "4611686018427387904", "3",
                 "13835058055282163712");
    CHECK_BINARY_STATUS(scheme_gcd, num("1/2"), num("2"),
                        SCHEME_ERROR_WRONG_TYPE);

    CHECK_UNARY(scheme_numerator, "6/4", "3");
    CHECK_UNARY(scheme_denominator, "6/4", "2");
    CHECK_UNARY(scheme_denominator, "-6/4", "2");
    CHECK_UNARY(scheme_numerator, "-6/4", "-3");
    CHECK_UNARY(scheme_denominator, "1.5", "2.0");
    CHECK_UNARY(scheme_numerator, "0.1", "3602879701896397.0");
    CHECK_UNARY(scheme_denominator, "0", "1");
    CHECK_UNARY(scheme_numerator, "5", "5");
    CHECK_UNARY(scheme_denominator, "1e300", "1.0");
    scheme_value r = scheme_false();
    CHECK(scheme_numerator(gc, num("+inf.0"), &r) == SCHEME_ERROR_WRONG_TYPE);
}

static void test_rounding(void)
{
    CHECK_UNARY(scheme_floor, "-4.3", "-5.0");
    CHECK_UNARY(scheme_ceiling, "-4.3", "-4.0");
    CHECK_UNARY(scheme_truncate, "-4.3", "-4.0");
    CHECK_UNARY(scheme_round, "-4.3", "-4.0");
    CHECK_UNARY(scheme_floor, "3.5", "3.0");
    CHECK_UNARY(scheme_ceiling, "3.5", "4.0");
    CHECK_UNARY(scheme_truncate, "3.5", "3.0");
    CHECK_UNARY(scheme_round, "3.5", "4.0");
    CHECK_UNARY(scheme_round, "2.5", "2.0");
    CHECK_UNARY(scheme_round, "-2.5", "-2.0");
    CHECK_UNARY(scheme_round, "0.5", "0.0");
    CHECK_UNARY(scheme_round, "-0.5", "-0.0");
    CHECK_UNARY(scheme_round, "0.49999999999999994", "0.0");
    CHECK_UNARY(scheme_round, "4503599627370497.0", "4503599627370497.0");
    CHECK_UNARY(scheme_round, "+inf.0", "+inf.0");
    CHECK_UNARY(scheme_floor, "+nan.0", "+nan.0");
    CHECK_UNARY(scheme_round, "7/2", "4");
    CHECK_UNARY(scheme_round, "5/2", "2");
    CHECK_UNARY(scheme_round, "-5/2", "-2");
    CHECK_UNARY(scheme_round, "-7/2", "-4");
    CHECK_UNARY(scheme_round, "1/3", "0");
    CHECK_UNARY(scheme_round, "2/3", "1");
    CHECK_UNARY(scheme_round, "-2/3", "-1");
    CHECK_UNARY(scheme_round, "7", "7");
    CHECK_UNARY(scheme_floor, "-7/2", "-4");
    CHECK_UNARY(scheme_ceiling, "-7/2", "-3");
    CHECK_UNARY(scheme_truncate, "-7/2", "-3");
    CHECK_UNARY(scheme_floor, "7/2", "3");
    CHECK_UNARY(scheme_ceiling, "7/2", "4");
    CHECK_UNARY(scheme_truncate, "7/2", "3");
    CHECK_UNARY(scheme_floor, "-1267650600228229401496703205377/2",
                "-633825300114114700748351602689");
    scheme_value r = scheme_false();
    CHECK(scheme_round(gc, num("1+i"), &r) == SCHEME_ERROR_WRONG_TYPE);

    CHECK_BINARY(scheme_rationalize, "3/10", "1/10", "1/3");
    CHECK_BINARY(scheme_rationalize, ".3", "1/10", "0.3333333333333333");
    CHECK_BINARY(scheme_rationalize, "-3/10", "1/10", "-1/3");
    CHECK_BINARY(scheme_rationalize, "3/10", "-1/10", "1/3");
    CHECK_BINARY(scheme_rationalize, "314159/100000", "1/1000", "201/64");
    CHECK_BINARY(scheme_rationalize, "5", "1/2", "5");
    CHECK_BINARY(scheme_rationalize, "1/4", "1/4", "0");
    CHECK_BINARY(scheme_rationalize, "22/7", "0", "22/7");
    CHECK_BINARY(scheme_rationalize, "-22/7", "0", "-22/7");
    CHECK_BINARY(scheme_rationalize, "1/1267650600228229401496703205376",
                 "0", "1/1267650600228229401496703205376");
    CHECK_BINARY(scheme_rationalize, "+inf.0", "3", "+inf.0");
    CHECK_BINARY(scheme_rationalize, "3", "+inf.0", "0.0");
    CHECK_BINARY(scheme_rationalize, "+inf.0", "+inf.0", "+nan.0");
    CHECK_BINARY(scheme_rationalize, "+nan.0", "1", "+nan.0");
}

static void test_elementary(void)
{
    CHECK_UNARY(scheme_exp, "0", "1");
    CHECK_UNARY(scheme_exp, "1", "2.718281828459045");
    CHECK_UNARY(scheme_exp, "0.0", "1.0");
    CHECK_UNARY(scheme_log, "1", "0");
    CHECK_UNARY(scheme_log, "1.0", "0.0");
    CHECK_UNARY(scheme_log, "0.0", "-inf.0");
    CHECK_UNARY(scheme_log, "-1", "0.0+3.141592653589793i");
    CHECK_BINARY(scheme_log_base, "100", "10", "2.0");
    CHECK_BINARY(scheme_log_base, "1000", "10", "3.0");
    CHECK_BINARY(scheme_log_base, "8", "2", "3.0");
    CHECK_BINARY(scheme_log_base, "1", "2.0", "0.0");
    CHECK_BINARY_STATUS(scheme_log_base, num("5"), num("1"),
                        SCHEME_ERROR_DIVISION_BY_ZERO);
    CHECK_UNARY(scheme_sin, "0", "0");
    CHECK_UNARY(scheme_cos, "0", "1");
    CHECK_UNARY(scheme_tan, "0", "0");
    CHECK_UNARY(scheme_asin, "0", "0");
    CHECK_UNARY(scheme_acos, "1", "0");
    CHECK_UNARY(scheme_atan, "0", "0");
    CHECK_UNARY(scheme_atan, "1", "0.7853981633974483");
    CHECK_UNARY(scheme_asin, "1", "1.5707963267948966");
    CHECK_UNARY(scheme_acos, "-1", "3.141592653589793");
    CHECK_BINARY(scheme_atan2, "1", "1", "0.7853981633974483");
    CHECK_BINARY(scheme_atan2, "1", "-1", "2.356194490192345");
    CHECK_BINARY_STATUS(scheme_atan2, num("1+i"), num("1"),
                        SCHEME_ERROR_WRONG_TYPE);

    /* Outside [-1, 1], the branch cuts decide the sign of the result. */
    scheme_value r = scheme_false();
    CHECK(scheme_asin(gc, num("2"), &r) == SCHEME_OK);
    CHECK(scheme_is_compnum(r)
          && scheme_flonum_value(scheme_compnum_real(r)) == PI / 2
          && scheme_flonum_value(scheme_compnum_imag(r)) < -1.3);
    CHECK(scheme_asin(gc, num("-2"), &r) == SCHEME_OK);
    CHECK(scheme_is_compnum(r)
          && scheme_flonum_value(scheme_compnum_imag(r)) > 1.3);
    CHECK(scheme_acos(gc, num("2"), &r) == SCHEME_OK);
    CHECK(scheme_is_compnum(r)
          && scheme_flonum_value(scheme_compnum_real(r)) == 0.0
          && scheme_flonum_value(scheme_compnum_imag(r)) > 1.3);

    CHECK(scheme_exp(gc, num("+3.141592653589793i"), &r) == SCHEME_OK);
    CHECK(scheme_is_compnum(r)
          && scheme_flonum_value(scheme_compnum_real(r)) == -1.0
          && fabs(scheme_flonum_value(scheme_compnum_imag(r))) < 1e-15);
    CHECK(scheme_log(gc, num("+i"), &r) == SCHEME_OK);
    CHECK(scheme_is_compnum(r)
          && scheme_flonum_value(scheme_compnum_imag(r)) == PI / 2);
}

static void test_roots_and_powers(void)
{
    CHECK_UNARY(scheme_sqrt, "9", "3");
    CHECK_UNARY(scheme_sqrt, "0", "0");
    CHECK_UNARY(scheme_sqrt, "2", "1.4142135623730951");
    CHECK_UNARY(scheme_sqrt, "1/4", "1/2");
    CHECK_UNARY(scheme_sqrt, "1/3", "0.5773502691896257");
    CHECK_UNARY(scheme_sqrt, "-1", "0+1i");
    CHECK_UNARY(scheme_sqrt, "-4/9", "0+2/3i");
    CHECK_UNARY(scheme_sqrt, "-2", "0.0+1.4142135623730951i");
    CHECK_UNARY(scheme_sqrt, "-4.0", "0.0+2.0i");
    CHECK_UNARY(scheme_sqrt, "-1.0-0.0i", "0.0+1.0i");
    CHECK_UNARY(scheme_sqrt, "-4.0+0.0i", "0.0+2.0i");
    CHECK_UNARY(scheme_sqrt, "-0.0", "-0.0");
    CHECK_UNARY(scheme_sqrt, "+inf.0", "+inf.0");
    CHECK_UNARY(scheme_sqrt, "-inf.0", "0.0+inf.0i");
    CHECK_UNARY(scheme_sqrt, "+nan.0", "+nan.0");
    CHECK_UNARY(scheme_sqrt, "1606938044258990275541962092341162602522202993"
                             "782792835301376",
                "1267650600228229401496703205376");
    CHECK_UNARY(scheme_sqrt, "#e2e400", "1.414213562373095e200");
    CHECK_UNARY(scheme_sqrt, "#e2e-400", "1.414213562373095e-200");
    CHECK_UNARY(scheme_sqrt, "-3.0+4.0i", "1.0+2.0i");
    /* Just above the tie between 2^53 and 2^53 + 2. */
    CHECK_UNARY(scheme_sqrt, "81129638414606699710187514626050",
                "9007199254740994.0");

    CHECK_PAIR(exact_integer_sqrt, "4", "0", "2", "0");
    CHECK_PAIR(exact_integer_sqrt, "5", "0", "2", "1");
    CHECK_PAIR(exact_integer_sqrt, "0", "0", "0", "0");
    CHECK_PAIR(exact_integer_sqrt, "1267650600228229401496703205377", "0",
               "1125899906842624", "1");
    scheme_value s = scheme_false();
    CHECK(scheme_exact_integer_sqrt(gc, num("-1"), &s, NULL)
          == SCHEME_ERROR_OUT_OF_RANGE);
    CHECK(scheme_exact_integer_sqrt(gc, num("4.0"), &s, NULL)
          == SCHEME_ERROR_WRONG_TYPE);

    CHECK_BINARY(scheme_expt, "2", "10", "1024");
    CHECK_BINARY(scheme_expt, "2", "100", "1267650600228229401496703205376");
    CHECK_BINARY(scheme_expt, "2", "-2", "1/4");
    CHECK_BINARY(scheme_expt, "2/3", "3", "8/27");
    CHECK_BINARY(scheme_expt, "-2/3", "-3", "-27/8");
    CHECK_BINARY(scheme_expt, "0", "0", "1");
    CHECK_BINARY(scheme_expt, "0.0", "0", "1.0");
    CHECK_BINARY(scheme_expt, "2.5", "0", "1.0");
    CHECK_BINARY(scheme_expt, "1.5+2.0i", "0", "1.0");
    CHECK_BINARY(scheme_expt, "0", "5", "0");
    CHECK_BINARY(scheme_expt, "0", "1/2", "0");
    CHECK_BINARY(scheme_expt, "0", "2.5", "0.0");
    CHECK_BINARY(scheme_expt, "0.0", "-1", "+inf.0");
    CHECK_BINARY(scheme_expt, "0.0", "0.0", "1.0");
    CHECK_BINARY(scheme_expt, "2", "0.5", "1.4142135623730951");
    CHECK_BINARY(scheme_expt, "2.0", "3", "8.0");
    CHECK_BINARY(scheme_expt, "4", "1/2", "2.0");
    CHECK_BINARY(scheme_expt, "-2.0", "3", "-8.0");
    CHECK_BINARY(scheme_expt, "1+i", "2", "0+2i");
    CHECK_BINARY(scheme_expt, "1+i", "-2", "0-1/2i");
    CHECK_BINARY(scheme_expt, "+i", "4611686018427387903", "0-1i");
    CHECK_BINARY(scheme_expt, "1", "1267650600228229401496703205376", "1");
    CHECK_BINARY(scheme_expt, "-1", "1267650600228229401496703205377", "-1");
    CHECK_BINARY(scheme_expt, "-1", "-1267650600228229401496703205376", "1");
    CHECK_BINARY_STATUS(scheme_expt, num("0"), num("-1"),
                        SCHEME_ERROR_DIVISION_BY_ZERO);
    CHECK_BINARY_STATUS(scheme_expt, num("0"), num("-1/2"),
                        SCHEME_ERROR_DIVISION_BY_ZERO);
    CHECK_BINARY_STATUS(scheme_expt, num("2"),
                        num("1267650600228229401496703205376"),
                        SCHEME_ERROR_RESTRICTION);
    CHECK_BINARY_STATUS(scheme_expt, num("2"), num("4611686018427387903"),
                        SCHEME_ERROR_RESTRICTION);

    scheme_value r = scheme_false();
    CHECK(scheme_expt(gc, num("-8"), num("1/3"), &r) == SCHEME_OK);
    CHECK(scheme_is_compnum(r)
          && fabs(scheme_flonum_value(scheme_compnum_real(r)) - 1.0) < 1e-15
          && fabs(scheme_flonum_value(scheme_compnum_imag(r)) - sqrt(3.0))
                 < 1e-15);
}

static void test_complex_parts(void)
{
    CHECK_BINARY(scheme_make_polar, "2", "0", "2");
    CHECK_BINARY(scheme_make_polar, "2.0", "0", "2.0");
    CHECK_BINARY(scheme_make_polar, "2", "0.0", "2.0+0.0i");
    scheme_value r = scheme_false();
    CHECK(scheme_make_polar(gc, num("2"), num("3.141592653589793"), &r)
          == SCHEME_OK);
    CHECK(scheme_is_compnum(r)
          && scheme_flonum_value(scheme_compnum_real(r)) == -2.0);

    CHECK(scheme_is_eq(scheme_real_part(num("3+4i")), scheme_make_fixnum(3)));
    CHECK(scheme_is_eq(scheme_imag_part(num("3+4i")), scheme_make_fixnum(4)));
    CHECK(scheme_is_eq(scheme_imag_part(num("2.5")), scheme_make_fixnum(0)));
    CHECK(scheme_is_eq(scheme_real_part(num("5")), scheme_make_fixnum(5)));

    CHECK_UNARY(scheme_magnitude, "3+4i", "5");
    CHECK_UNARY(scheme_magnitude, "-5", "5");
    CHECK_UNARY(scheme_magnitude, "1+i", "1.4142135623730951");
    CHECK_UNARY(scheme_magnitude, "3.0-4.0i", "5.0");
    CHECK_UNARY(scheme_magnitude, "1/2+1i", "1.118033988749895");
    CHECK_UNARY(scheme_angle, "1", "0");
    CHECK_UNARY(scheme_angle, "-1", "3.141592653589793");
    CHECK_UNARY(scheme_angle, "1.0", "0.0");
    CHECK_UNARY(scheme_angle, "+i", "1.5707963267948966");
    CHECK_UNARY(scheme_angle, "-1.0-0.0i", "-3.141592653589793");
}

static uint64_t next_random(uint64_t *state)
{
    *state ^= *state << 13;
    *state ^= *state >> 7;
    *state ^= *state << 17;
    return *state;
}

/* A random exact rational, sometimes with many digits. */
static scheme_value random_rational(uint64_t *state)
{
    char buf[128];
    size_t n = 0;
    if (next_random(state) % 2)
        buf[n++] = '-';
    int digits = 1 + (int)(next_random(state) % 40);
    for (int i = 0; i < digits; i++)
        buf[n++] = (char)('0' + next_random(state) % 10);
    if (next_random(state) % 2) {
        buf[n++] = '/';
        digits = 1 + (int)(next_random(state) % 30);
        buf[n++] = (char)('1' + next_random(state) % 9);
        for (int i = 1; i < digits; i++)
            buf[n++] = (char)('0' + next_random(state) % 10);
    }
    buf[n] = '\0';
    return num(buf);
}

static bool equal_numbers(scheme_value a, scheme_value b)
{
    bool equal = false;
    return scheme_number_equal(gc, a, b, &equal) == SCHEME_OK && equal;
}

/* Exact arithmetic must satisfy the identities of the rationals. */
static void test_exact_identities(void)
{
    uint64_t state = 0x853c49e6748fea9bu;
    int failures = 0;
    for (int i = 0; i < 3000; i++) {
        scheme_value t[6];
        for (int j = 0; j < 6; j++)
            t[j] = scheme_make_fixnum(0);
        SCHEME_GC_PROTECT_ARRAY(gc, t);
        t[0] = random_rational(&state);
        t[1] = random_rational(&state);
        bool ok = scheme_add(gc, t[0], t[1], &t[2]) == SCHEME_OK
                  && scheme_subtract(gc, t[2], t[1], &t[3]) == SCHEME_OK
                  && equal_numbers(t[3], t[0]);
        if (!scheme_is_zero(t[1])) {
            ok = ok && scheme_multiply(gc, t[0], t[1], &t[2]) == SCHEME_OK
                 && scheme_divide(gc, t[2], t[1], &t[3]) == SCHEME_OK
                 && equal_numbers(t[3], t[0]);
        }
        /* The order agrees with the sign of the difference. */
        scheme_order order;
        ok = ok && scheme_compare(gc, t[0], t[1], &order) == SCHEME_OK
             && scheme_subtract(gc, t[0], t[1], &t[2]) == SCHEME_OK
             && (int)order == (scheme_is_positive(t[2])   ? 1
                               : scheme_is_negative(t[2]) ? -1
                                                          : 0);
        /* n = q*d + r with r between 0 and d. */
        ok = ok && scheme_floor(gc, t[0], &t[4]) == SCHEME_OK
             && scheme_floor(gc, t[1], &t[5]) == SCHEME_OK;
        if (ok && !scheme_is_zero(t[5])) {
            ok = scheme_floor_divide(gc, t[4], t[5], &t[2], &t[3])
                     == SCHEME_OK
                 && (scheme_is_zero(t[3])
                     || scheme_is_negative(t[3]) == scheme_is_negative(t[5]))
                 && scheme_multiply(gc, t[2], t[5], &t[2]) == SCHEME_OK
                 && scheme_add(gc, t[2], t[3], &t[2]) == SCHEME_OK
                 && equal_numbers(t[2], t[4]);
        }
        /* Rounding to nearest is never more than half away. */
        ok = ok && scheme_round(gc, t[0], &t[2]) == SCHEME_OK
             && scheme_subtract(gc, t[0], t[2], &t[2]) == SCHEME_OK
             && scheme_abs(gc, t[2], &t[2]) == SCHEME_OK
             && scheme_compare(gc, t[2], num("1/2"), &order) == SCHEME_OK
             && order != SCHEME_ORDER_GREATER;
        if (!ok && failures++ < 5)
            fprintf(stderr, "identity failed for %s", show(t[0]));
        if (!ok && failures <= 5)
            fprintf(stderr, " and %s\n", show(t[1]));
        SCHEME_GC_UNPROTECT(gc, t);
    }
    CHECK_EQ_INT(failures, 0);
}

/* Roots of integers that doubles hold exactly must round like sqrt(). */
static void test_sqrt_rounding(void)
{
    uint64_t state = 0xda942042e4dd58b5u;
    int failures = 0;
    for (int i = 0; i < 5000; i++) {
        intptr_t n = (intptr_t)(next_random(&state) >> (11 + i % 30));
        scheme_value r = scheme_false();
        double expected = sqrt((double)n);
        bool ok = scheme_sqrt(gc, scheme_make_fixnum(n), &r) == SCHEME_OK;
        if (ok && scheme_is_flonum(r))
            ok = scheme_flonum_value(r) == expected;
        else if (ok)
            ok = scheme_is_fixnum(r) && (double)scheme_fixnum_value(r)
                                            == expected;
        if (!ok && failures++ < 5)
            fprintf(stderr, "sqrt of %ld is wrong\n", (long)n);
    }
    CHECK_EQ_INT(failures, 0);
}

int main(void)
{
    gc = scheme_gc_new();
    test_add_subtract();
    test_multiply_divide();
    test_compare();
    test_predicates();
    test_integer_division();
    test_rounding();
    test_elementary();
    test_roots_and_powers();
    test_complex_parts();
    test_exact_identities();
    test_sqrt_rounding();
    scheme_gc_free(gc);
    return CHECK_DONE();
}
