#include "bigint.h"
#include "check.h"

#include <stdlib.h>

/* Parses a decimal string; the bigint must be freed by the caller. */
static bigint *parse(const char *s, int radix)
{
    bigint *a = bigint_new();
    CHECK(a != NULL);
    CHECK(bigint_from_ascii(a, s, strlen(s), radix));
    return a;
}

static void check_ascii(const bigint *a, int radix, const char *expected)
{
    size_t len = 0;
    CHECK(bigint_ascii_length(a, radix, &len));
    char *buf = malloc(len + 1);
    CHECK(bigint_to_ascii(a, radix, buf));
    CHECK_EQ_BYTES(buf, len, expected);
    CHECK(buf[len] == '\0');
    free(buf);
}

static void check_decimal(const bigint *a, const char *expected)
{
    check_ascii(a, 10, expected);
}

static void test_new(void)
{
    bigint *a = bigint_new();
    CHECK(a != NULL);
    CHECK_EQ_INT(bigint_sign(a), 0);
    CHECK(bigint_is_int(a));
    CHECK_EQ_INT(bigint_get_int(a), 0);
    CHECK_EQ_INT(bigint_bit_length(a), 0);
    CHECK(bigint_is_even(a));
    CHECK(bigint_memory_size(a) > 0);
    check_decimal(a, "0");
    bigint_free(a);
    bigint_free(NULL);
}

static void test_int_conversion(void)
{
    static const intmax_t values[] = {
        0, 1, -1, 42, -42, INT32_MAX, INT32_MIN, INTMAX_MAX, INTMAX_MIN,
        INTMAX_MAX - 1, INTMAX_MIN + 1,
    };
    bigint *a = bigint_new();
    for (size_t i = 0; i < sizeof(values) / sizeof(*values); i++) {
        bigint_set_int(a, values[i]);
        CHECK(bigint_is_int(a));
        CHECK_EQ_INT(bigint_get_int(a), values[i]);
        CHECK_EQ_INT(bigint_sign(a), values[i] > 0 ? 1 : values[i] < 0 ? -1
                                                                       : 0);
    }

    bigint_set_int(a, INTMAX_MIN);
    check_decimal(a, "-9223372036854775808");
    bigint_set_int(a, INTMAX_MAX);
    check_decimal(a, "9223372036854775807");
    bigint_free(a);

    /* Just outside the range of intmax_t. */
    bigint *above = parse("9223372036854775808", 10);
    CHECK(!bigint_is_int(above));
    bigint *below = parse("-9223372036854775809", 10);
    CHECK(!bigint_is_int(below));
    bigint *huge = parse("-18446744073709551616", 10);
    CHECK(!bigint_is_int(huge));
    bigint_free(above);
    bigint_free(below);
    bigint_free(huge);
}

static void test_arithmetic(void)
{
    bigint *a = parse("123456789012345678901234567890", 10);
    bigint *b = parse("-987654321098765432109876543210", 10);
    bigint *r = bigint_new();

    CHECK(bigint_add(r, a, b));
    check_decimal(r, "-864197532086419753208641975320");
    CHECK(bigint_sub(r, a, b));
    check_decimal(r, "1111111110111111111011111111100");
    CHECK(bigint_mul(r, a, b));
    check_decimal(r, "-121932631137021795226185032733622923"
                     "332237463801111263526900");
    CHECK(bigint_neg(r, b));
    check_decimal(r, "987654321098765432109876543210");
    CHECK(bigint_abs(r, b));
    check_decimal(r, "987654321098765432109876543210");
    CHECK(bigint_abs(r, a));
    check_decimal(r, "123456789012345678901234567890");

    CHECK_EQ_INT(bigint_compare(a, b), 1);
    CHECK_EQ_INT(bigint_compare(b, a), -1);
    CHECK_EQ_INT(bigint_compare(a, a), 0);
    CHECK_EQ_INT(bigint_sign(b), -1);
    CHECK(bigint_is_even(a));
    CHECK(bigint_is_even(b));

    /* Results may alias arguments. */
    CHECK(bigint_add(a, a, a));
    check_decimal(a, "246913578024691357802469135780");
    CHECK(bigint_mul(b, b, b));
    check_decimal(b, "975461057985063252587258039935650053"
                     "345677488187778997104100");

    bigint_free(a);
    bigint_free(b);
    bigint_free(r);
}

static void test_factorial(void)
{
    bigint *f = bigint_new();
    bigint *k = bigint_new();
    bigint_set_int(f, 1);
    for (intmax_t i = 2; i <= 30; i++) {
        bigint_set_int(k, i);
        CHECK(bigint_mul(f, f, k));
    }
    check_decimal(f, "265252859812191058636308480000000");
    CHECK_EQ_INT(bigint_bit_length(f), 108);
    bigint_free(f);
    bigint_free(k);
}

static void check_division(intmax_t a, intmax_t b, intmax_t q, intmax_t rem)
{
    bigint *x = bigint_new(), *y = bigint_new();
    bigint *bq = bigint_new(), *br = bigint_new();
    bigint_set_int(x, a);
    bigint_set_int(y, b);
    CHECK(bigint_divide_truncate(bq, br, x, y));
    CHECK_EQ_INT(bigint_get_int(bq), q);
    CHECK_EQ_INT(bigint_get_int(br), rem);

    CHECK(bigint_divide_truncate(bq, NULL, x, y));
    CHECK_EQ_INT(bigint_get_int(bq), q);
    CHECK(bigint_divide_truncate(NULL, br, x, y));
    CHECK_EQ_INT(bigint_get_int(br), rem);

    /* The quotient may replace the dividend. */
    CHECK(bigint_divide_truncate(x, br, x, y));
    CHECK_EQ_INT(bigint_get_int(x), q);
    bigint_free(x);
    bigint_free(y);
    bigint_free(bq);
    bigint_free(br);
}

static void test_division(void)
{
    check_division(7, 2, 3, 1);
    check_division(-7, 2, -3, -1);
    check_division(7, -2, -3, 1);
    check_division(-7, -2, 3, -1);
    check_division(6, 3, 2, 0);
    check_division(0, 5, 0, 0);
    check_division(1, 5, 0, 1);

    bigint *a = parse("1000000000000000000000000000000000000001", 10);
    bigint *b = parse("1000000000000000000000", 10);
    bigint *q = bigint_new(), *rem = bigint_new();
    CHECK(bigint_divide_truncate(q, rem, a, b));
    check_decimal(q, "1000000000000000000");
    check_decimal(rem, "1");
    bigint_free(a);
    bigint_free(b);
    bigint_free(q);
    bigint_free(rem);
}

static void test_gcd_pow_sqrt(void)
{
    bigint *a = parse("-48", 10), *b = parse("180", 10);
    bigint *r = bigint_new();
    CHECK(bigint_gcd(r, a, b));
    check_decimal(r, "12");
    bigint_set_int(a, 0);
    CHECK(bigint_gcd(r, a, b));
    check_decimal(r, "180");

    bigint_set_int(a, 2);
    CHECK(bigint_pow(r, a, 100));
    check_decimal(r, "1267650600228229401496703205376");
    CHECK_EQ_INT(bigint_bit_length(r), 101);
    CHECK(bigint_pow(r, a, 0));
    check_decimal(r, "1");
    bigint_set_int(a, -3);
    CHECK(bigint_pow(r, a, 3));
    check_decimal(r, "-27");

    bigint_set_int(a, -3);
    CHECK(bigint_shift_left(r, a, 100));
    check_decimal(r, "-3802951800684688204490109616128");
    CHECK(bigint_shift_left(r, a, 0));
    check_decimal(r, "-3");

    bigint *big = parse("10000000000000000000000000000000000000001", 10);
    CHECK(bigint_sqrt(r, big));
    check_decimal(r, "100000000000000000000");
    bigint_set_int(a, 15);
    CHECK(bigint_sqrt(r, a));
    check_decimal(r, "3");
    bigint_set_int(a, 16);
    CHECK(bigint_sqrt(r, a));
    check_decimal(r, "4");
    bigint_set_int(a, 0);
    CHECK(bigint_sqrt(r, a));
    check_decimal(r, "0");

    bigint_free(a);
    bigint_free(b);
    bigint_free(r);
    bigint_free(big);
}

static void test_ascii(void)
{
    bigint *a = parse("255", 10);
    check_ascii(a, 2, "11111111");
    check_ascii(a, 8, "377");
    check_ascii(a, 16, "ff");
    check_ascii(a, 36, "73");
    bigint_free(a);

    a = parse("-FF", 16);
    check_decimal(a, "-255");
    bigint_free(a);
    a = parse("+ff", 16);
    check_decimal(a, "255");
    bigint_free(a);
    a = parse("zz", 36);
    check_decimal(a, "1295");
    bigint_free(a);
    a = parse("-0", 10);
    check_decimal(a, "0");
    CHECK_EQ_INT(bigint_sign(a), 0);
    bigint_free(a);
    a = parse("000123", 10);
    check_decimal(a, "123");
    bigint_free(a);

    /* The length counts only the given bytes. */
    bigint *b = bigint_new();
    CHECK(bigint_from_ascii(b, "12345", 3, 10));
    check_decimal(b, "123");
    bigint_free(b);

    const char *hex = "-123456789abcdef0123456789abcdef0123456789abcdef";
    a = parse(hex, 16);
    check_ascii(a, 16, hex);
    bigint_free(a);
}

int main(void)
{
    test_new();
    test_int_conversion();
    test_arithmetic();
    test_factorial();
    test_division();
    test_gcd_pow_sqrt();
    test_ascii();
    return CHECK_DONE();
}
