#include "check.h"
#include "number.h"

#include <float.h>
#include <math.h>
#include <stdlib.h>

static scheme_value integer_from_ascii(scheme_gc *gc, const char *s) {
  bigint *b = bigint_new();
  CHECK(bigint_from_ascii(b, s, strlen(s), 10));
  scheme_value v = scheme_false();
  CHECK(scheme_make_integer_from_bigint(gc, b, &v));
  return v;
}

/* 2^e as an exact integer. */
static scheme_value power_of_two(scheme_gc *gc, size_t e) {
  bigint *b = bigint_new();
  bigint_set_int(b, 1);
  CHECK(bigint_shift_left(b, b, e));
  scheme_value v = scheme_false();
  CHECK(scheme_make_integer_from_bigint(gc, b, &v));
  return v;
}

static void check_bignum(scheme_value v, const char *expected) {
  CHECK(scheme_is_bignum(v));
  if (!scheme_is_bignum(v))
    return;
  size_t len;
  CHECK(bigint_ascii_length(scheme_bignum_value(v), 10, &len));
  char *buf = malloc(len + 1);
  CHECK(bigint_to_ascii(scheme_bignum_value(v), 10, buf));
  CHECK_EQ_BYTES(buf, len, expected);
  free(buf);
}

static scheme_value rational(scheme_gc *gc, scheme_value n, scheme_value d) {
  scheme_value r = scheme_false();
  CHECK(scheme_make_rational(gc, n, d, &r));
  return r;
}

static scheme_value fix(intptr_t n) { return scheme_make_fixnum(n); }

static void check_ratnum(scheme_value r, intptr_t n, intptr_t d) {
  CHECK(scheme_is_ratnum(r));
  if (!scheme_is_ratnum(r))
    return;
  CHECK_EQ_INT(scheme_fixnum_value(scheme_ratnum_numerator(r)), n);
  CHECK_EQ_INT(scheme_fixnum_value(scheme_ratnum_denominator(r)), d);
}

static void test_integers(void) {
  scheme_gc *gc = scheme_gc_new();
  scheme_value v = scheme_false();
  CHECK(scheme_make_integer(gc, SCHEME_FIXNUM_MAX, &v));
  CHECK(scheme_is_fixnum(v));
  CHECK(scheme_make_integer(gc, SCHEME_FIXNUM_MIN, &v));
  CHECK(scheme_is_fixnum(v));

  CHECK(scheme_make_integer(gc, (intmax_t)SCHEME_FIXNUM_MAX + 1, &v));
  check_bignum(v, "4611686018427387904");
  CHECK_EQ_INT(scheme_type_of(v), SCHEME_TYPE_BIGNUM);
  CHECK(scheme_is_immutable(v));
  CHECK(scheme_make_integer(gc, INTMAX_MIN, &v));
  check_bignum(v, "-9223372036854775808");

  CHECK(scheme_is_fixnum(integer_from_ascii(gc, "-12345")));
  check_bignum(integer_from_ascii(gc, "100000000000000000000"),
               "100000000000000000000");

  CHECK(scheme_is_exact_integer(v));
  CHECK(scheme_is_exact(v));
  CHECK(scheme_is_real(v));
  CHECK(scheme_is_number(v));
  CHECK(!scheme_is_number(scheme_false()));
  scheme_gc_free(gc);
}

static void test_rationals(void) {
  scheme_gc *gc = scheme_gc_new();
  check_ratnum(rational(gc, fix(6), fix(4)), 3, 2);
  check_ratnum(rational(gc, fix(-6), fix(4)), -3, 2);
  check_ratnum(rational(gc, fix(6), fix(-4)), -3, 2);
  check_ratnum(rational(gc, fix(-6), fix(-4)), 3, 2);
  CHECK(scheme_is_eq(rational(gc, fix(4), fix(2)), fix(2)));
  CHECK(scheme_is_eq(rational(gc, fix(-4), fix(-2)), fix(2)));
  CHECK(scheme_is_eq(rational(gc, fix(0), fix(-5)), fix(0)));
  CHECK(scheme_is_eq(rational(gc, fix(7), fix(1)), fix(7)));

  scheme_value r = rational(gc, fix(1), fix(3));
  CHECK_EQ_INT(scheme_type_of(r), SCHEME_TYPE_RATNUM);
  CHECK(scheme_is_exact(r));
  CHECK(scheme_is_exact_rational(r));
  CHECK(!scheme_is_exact_integer(r));
  CHECK(scheme_is_immutable(r));

  /* Negating the smallest fixnum leaves the fixnum range. */
  r = rational(gc, fix(SCHEME_FIXNUM_MIN), fix(-3));
  CHECK(scheme_is_ratnum(r));
  check_bignum(scheme_ratnum_numerator(r), "4611686018427387904");
  CHECK_EQ_INT(scheme_fixnum_value(scheme_ratnum_denominator(r)), 3);
  r = rational(gc, fix(SCHEME_FIXNUM_MIN), fix(-1));
  check_bignum(r, "4611686018427387904");

  /* Bignum arguments. */
  CHECK(scheme_is_eq(rational(gc, power_of_two(gc, 100), power_of_two(gc, 98)),
                     fix(4)));
  r = rational(gc, power_of_two(gc, 100), fix(-6));
  CHECK(scheme_is_ratnum(r));
  check_bignum(scheme_ratnum_numerator(r), "-633825300114114700748351602688");
  CHECK_EQ_INT(scheme_fixnum_value(scheme_ratnum_denominator(r)), 3);
  r = rational(gc, fix(3), power_of_two(gc, 100));
  CHECK_EQ_INT(scheme_fixnum_value(scheme_ratnum_numerator(r)), 3);
  check_bignum(scheme_ratnum_denominator(r), "1267650600228229401496703205376");
  scheme_gc_free(gc);
}

static void test_flonums_and_compnums(void) {
  scheme_gc *gc = scheme_gc_new();
  scheme_value f = scheme_false();
  CHECK(scheme_make_flonum(gc, -2.5, &f));
  CHECK(scheme_is_flonum(f));
  CHECK_EQ_INT(scheme_type_of(f), SCHEME_TYPE_FLONUM);
  CHECK(scheme_flonum_value(f) == -2.5);
  CHECK(!scheme_is_exact(f));
  CHECK(scheme_is_real(f));
  CHECK(scheme_is_immutable(f));

  scheme_value z = scheme_false();
  CHECK(scheme_make_rectangular(gc, fix(1), fix(0), &z));
  CHECK(scheme_is_eq(z, fix(1)));

  CHECK(scheme_make_rectangular(gc, fix(1), fix(2), &z));
  CHECK(scheme_is_compnum(z));
  CHECK_EQ_INT(scheme_type_of(z), SCHEME_TYPE_COMPNUM);
  CHECK(scheme_is_exact(z));
  CHECK(!scheme_is_real(z));
  CHECK(scheme_is_number(z));
  CHECK(scheme_is_immutable(z));
  CHECK(scheme_is_eq(scheme_compnum_real(z), fix(1)));
  CHECK(scheme_is_eq(scheme_compnum_imag(z), fix(2)));

  /* An inexact zero imaginary part keeps the number complex. */
  scheme_value zero = scheme_false();
  CHECK(scheme_make_flonum(gc, 0.0, &zero));
  CHECK(scheme_make_rectangular(gc, f, zero, &z));
  CHECK(scheme_is_compnum(z));

  /* Mixed exactness becomes inexact. */
  CHECK(scheme_make_rectangular(gc, rational(gc, fix(1), fix(2)), f, &z));
  CHECK(scheme_is_compnum(z));
  CHECK(!scheme_is_exact(z));
  CHECK(scheme_flonum_value(scheme_compnum_real(z)) == 0.5);
  CHECK(scheme_flonum_value(scheme_compnum_imag(z)) == -2.5);
  CHECK(scheme_make_rectangular(gc, f, fix(3), &z));
  CHECK(scheme_flonum_value(scheme_compnum_imag(z)) == 3.0);
  scheme_gc_free(gc);
}

static double to_double(scheme_value v) {
  double d = NAN;
  CHECK(scheme_real_to_double(v, &d));
  return d;
}

static bool same_double(double a, double b) {
  return memcmp(&a, &b, sizeof(a)) == 0;
}

static void test_to_double(void) {
  scheme_gc *gc = scheme_gc_new();
  CHECK(to_double(fix(0)) == 0.0);
  CHECK(to_double(fix(-42)) == -42.0);
  CHECK(to_double(power_of_two(gc, 100)) == ldexp(1, 100));
  CHECK(to_double(integer_from_ascii(gc, "-100000000000000000000")) == -1e20);

  /* Ties round to even. */
  CHECK(to_double(integer_from_ascii(gc, "9007199254740993")) ==
        9007199254740992.0);
  CHECK(to_double(integer_from_ascii(gc, "9007199254740995")) ==
        9007199254740996.0);
  CHECK(to_double(integer_from_ascii(gc, "18014398509481986")) ==
        18014398509481984.0);

  /* Around the largest double. */
  scheme_value max = scheme_false();
  double dmax = DBL_MAX;
  scheme_value f = scheme_false();
  CHECK(scheme_make_flonum(gc, dmax, &f));
  CHECK(scheme_exact(gc, f, &max) == SCHEME_OK);
  CHECK(to_double(max) == DBL_MAX);
  CHECK(isinf(to_double(power_of_two(gc, 1024))));
  CHECK(isinf(to_double(power_of_two(gc, 5000))));

  /* Rationals, including subnormal and underflowing results. */
  CHECK(to_double(rational(gc, fix(1), fix(3))) == 1.0 / 3.0);
  CHECK(to_double(rational(gc, fix(-2), fix(3))) == -2.0 / 3.0);
  CHECK(to_double(rational(gc, fix(1), fix(10))) == 0.1);
  CHECK(to_double(rational(gc, fix(1), power_of_two(gc, 1074))) ==
        ldexp(1, -1074));
  CHECK(to_double(rational(gc, fix(1), power_of_two(gc, 1075))) == 0.0);
  CHECK(to_double(rational(gc, fix(3), power_of_two(gc, 1076))) ==
        ldexp(1, -1074));
  CHECK(to_double(rational(gc, fix(3), power_of_two(gc, 1075))) ==
        ldexp(2, -1074));
  CHECK(to_double(rational(gc, fix(1), power_of_two(gc, 1022))) == DBL_MIN);

  /* Rounding to 53 bits first would create a tie and round to zero. */
  CHECK(to_double(rational(gc, fix(((intptr_t)1 << 60) + 1),
                           power_of_two(gc, 1135))) == DBL_TRUE_MIN);
  CHECK(to_double(rational(gc, fix(((intptr_t)3 << 59) - 1),
                           power_of_two(gc, 1134))) == DBL_TRUE_MIN);
  CHECK(to_double(rational(gc, fix(1), power_of_two(gc, 5000))) == 0.0);
  CHECK(to_double(rational(gc, power_of_two(gc, 3000),
                           power_of_two(gc, 2000) /* 2^1000 */)) ==
        ldexp(1, 1000));
  scheme_gc_free(gc);
}

/* Deterministic pseudo-random numbers for reproducible tests. */
static uint64_t next_random(uint64_t *state) {
  *state ^= *state << 13;
  *state ^= *state >> 7;
  *state ^= *state << 17;
  return *state;
}

/* Conversions of fractions of 53-bit integers must match IEEE division. */
static void test_ratio_rounding_against_division(void) {
  scheme_gc *gc = scheme_gc_new();
  uint64_t state = 88172645463325252u;
  bool all_match = true;
  for (int i = 0; i < 20000; i++) {
    intptr_t n = (intptr_t)(next_random(&state) >> (11 + i % 40));
    intptr_t d = (intptr_t)(next_random(&state) >> (11 + i % 37)) + 1;
    if (i % 2)
      n = -n;
    double expected = (double)n / (double)d;
    all_match = all_match &&
                same_double(to_double(rational(gc, fix(n), fix(d))), expected);
  }
  CHECK(all_match);
  scheme_gc_free(gc);
}

static void test_exact(void) {
  scheme_gc *gc = scheme_gc_new();
  scheme_value f = scheme_false(), e = scheme_false();

  CHECK(scheme_make_flonum(gc, 0.5, &f));
  CHECK(scheme_exact(gc, f, &e) == SCHEME_OK);
  check_ratnum(e, 1, 2);
  CHECK(scheme_make_flonum(gc, -0.0, &f));
  CHECK(scheme_exact(gc, f, &e) == SCHEME_OK);
  CHECK(scheme_is_eq(e, fix(0)));
  CHECK(scheme_make_flonum(gc, -3.0, &f));
  CHECK(scheme_exact(gc, f, &e) == SCHEME_OK);
  CHECK(scheme_is_eq(e, fix(-3)));
  CHECK(scheme_make_flonum(gc, 0.1, &f));
  CHECK(scheme_exact(gc, f, &e) == SCHEME_OK);
  CHECK(scheme_is_ratnum(e));
  CHECK_EQ_INT(scheme_fixnum_value(scheme_ratnum_numerator(e)),
               3602879701896397);
  CHECK_EQ_INT(scheme_fixnum_value(scheme_ratnum_denominator(e)),
               36028797018963968);
  CHECK(scheme_make_flonum(gc, 1e30, &f));
  CHECK(scheme_exact(gc, f, &e) == SCHEME_OK);
  check_bignum(e, "1000000000000000019884624838656");
  CHECK(scheme_make_flonum(gc, ldexp(1, -1074), &f));
  CHECK(scheme_exact(gc, f, &e) == SCHEME_OK);
  CHECK(scheme_is_eq(scheme_ratnum_numerator(e), fix(1)));
  CHECK(to_double(scheme_ratnum_denominator(e)) == ldexp(1, 1074));

  /* Exact numbers are returned as they are. */
  scheme_value r = rational(gc, fix(2), fix(3));
  CHECK(scheme_exact(gc, r, &e) == SCHEME_OK);
  CHECK(scheme_is_eq(e, r));
  scheme_gc_free(gc);
}

static void test_inexact(void) {
  scheme_gc *gc = scheme_gc_new();
  scheme_value i = scheme_false();
  CHECK(scheme_inexact(gc, rational(gc, fix(1), fix(4)), &i) == SCHEME_OK);
  CHECK(scheme_is_flonum(i));
  CHECK(scheme_flonum_value(i) == 0.25);
  CHECK(scheme_inexact(gc, fix(-7), &i) == SCHEME_OK);
  CHECK(scheme_flonum_value(i) == -7.0);

  scheme_value f = scheme_false(), same = scheme_false();
  CHECK(scheme_make_flonum(gc, 1.5, &f));
  CHECK(scheme_inexact(gc, f, &same) == SCHEME_OK);
  CHECK(scheme_is_eq(same, f));

  scheme_value z = scheme_false();
  CHECK(scheme_make_rectangular(gc, rational(gc, fix(1), fix(2)), fix(-3), &z));
  CHECK(scheme_inexact(gc, z, &i) == SCHEME_OK);
  CHECK(scheme_is_compnum(i) && !scheme_is_exact(i));
  CHECK(scheme_flonum_value(scheme_compnum_real(i)) == 0.5);
  CHECK(scheme_flonum_value(scheme_compnum_imag(i)) == -3.0);

  scheme_value back = scheme_false();
  CHECK(scheme_exact(gc, i, &back) == SCHEME_OK);
  CHECK(scheme_is_compnum(back) && scheme_is_exact(back));
  check_ratnum(scheme_compnum_real(back), 1, 2);
  CHECK(scheme_is_eq(scheme_compnum_imag(back), fix(-3)));
  scheme_gc_free(gc);
}

/* Whether d becomes a flonum without a heap object, keeping its bits. */
static bool is_immediate(scheme_gc *gc, double d) {
  scheme_value f = scheme_false();
  CHECK(scheme_make_flonum(gc, d, &f));
  CHECK(scheme_is_flonum(f) && same_double(scheme_flonum_value(f), d));
  return !scheme__is_object(f);
}

static void test_immediate_flonums(void) {
  scheme_gc *gc = scheme_gc_new();
  bool immediate = SCHEME__IMMEDIATE_FLONUMS;
  CHECK(is_immediate(gc, 0.0) == immediate);
  CHECK(is_immediate(gc, -0.0) == immediate);
  CHECK(is_immediate(gc, 1.5) == immediate);
  CHECK(is_immediate(gc, -1e38) == immediate);
  CHECK(is_immediate(gc, ldexp(1, -126)) == immediate);
  CHECK(is_immediate(gc, -ldexp(1, -126)) == immediate);
  CHECK(is_immediate(gc, nextafter(ldexp(1, 129), 0)) == immediate);

  /* Beyond the range, and the specials, are heap objects. */
  CHECK(!is_immediate(gc, nextafter(ldexp(1, -126), 0)));
  CHECK(!is_immediate(gc, ldexp(1, -127)));
  CHECK(!is_immediate(gc, ldexp(1, 129)));
  CHECK(!is_immediate(gc, -1e300));
  CHECK(!is_immediate(gc, 4.9e-324));
  CHECK(!is_immediate(gc, INFINITY));
  CHECK(!is_immediate(gc, -INFINITY));
  scheme_value nan = scheme_false();
  CHECK(scheme_make_flonum(gc, NAN, &nan));
  CHECK(scheme__is_object(nan) && isnan(scheme_flonum_value(nan)));

  /* Every double keeps its bits, whatever its form. */
  uint64_t state = 88172645463325252u;
  bool all_match = true;
  for (int i = 0; i < 100000; i++) {
    uint64_t bits = next_random(&state);
    /* Half of them with an exponent near the immediate range. */
    if (i % 2 == 0)
      bits = (bits & ~((uint64_t)0x7FF << 52)) | (uint64_t)(880 + bits % 290)
                                                     << 52;
    double x;
    memcpy(&x, &bits, sizeof(x));
    scheme_value f = scheme_false();
    CHECK(scheme_make_flonum(gc, x, &f));
    double y = scheme_flonum_value(f);
    all_match = all_match && (same_double(x, y) || (isnan(x) && isnan(y)));
  }
  CHECK(all_match);
  scheme_gc_free(gc);
}

/* exact followed by inexact must reproduce every finite double exactly. */
static void test_round_trip(void) {
  scheme_gc *gc = scheme_gc_new();
  uint64_t state = 2463534242u;
  bool all_match = true;
  int tested = 0;
  while (tested < 20000) {
    uint64_t bits = next_random(&state);
    double x;
    memcpy(&x, &bits, sizeof(x));
    if (!isfinite(x))
      continue;
    tested++;
    scheme_value f = scheme_false(), e = scheme_false();
    CHECK(scheme_make_flonum(gc, x, &f));
    CHECK(scheme_exact(gc, f, &e) == SCHEME_OK);
    double y = NAN;
    CHECK(scheme_real_to_double(e, &y));
    /* -0.0 becomes exact 0 and comes back as 0.0. */
    all_match = all_match && (same_double(x, y) || (x == 0 && y == 0));
  }
  CHECK(all_match);

  static const double special[] = {
      DBL_MAX,
      -DBL_MAX,
      DBL_MIN,
      -DBL_MIN,
      DBL_TRUE_MIN,
      -DBL_TRUE_MIN,
      DBL_MIN - DBL_TRUE_MIN,
      1.0,
      -1.0,
      DBL_EPSILON,
      1.0 + DBL_EPSILON,
  };
  for (size_t i = 0; i < sizeof(special) / sizeof(*special); i++) {
    scheme_value f = scheme_false(), e = scheme_false();
    CHECK(scheme_make_flonum(gc, special[i], &f));
    CHECK(scheme_exact(gc, f, &e) == SCHEME_OK);
    CHECK(same_double(to_double(e), special[i]));
  }
  scheme_gc_free(gc);
}

static void test_collection(void) {
  scheme_gc *gc = scheme_gc_new();
  scheme_value r = scheme_false(), z = scheme_false();
  SCHEME_GC_PROTECT(gc, r);
  SCHEME_GC_PROTECT(gc, z);
  r = rational(gc, power_of_two(gc, 200), fix(3));
  CHECK(scheme_make_rectangular(gc, r, power_of_two(gc, 100), &z));
  scheme_value garbage = power_of_two(gc, 300);
  (void)garbage;

  scheme_gc_collect(gc);
  CHECK_EQ_INT(scheme_gc_object_count(gc), 4);
  check_bignum(scheme_ratnum_numerator(r),
               "16069380442589902755419620923411626025"
               "22202993782792835301376");
  check_bignum(scheme_compnum_imag(z), "1267650600228229401496703205376");

  SCHEME_GC_UNPROTECT(gc, z);
  SCHEME_GC_UNPROTECT(gc, r);
  scheme_gc_collect(gc);
  CHECK_EQ_INT(scheme_gc_object_count(gc), 0);
  CHECK_EQ_INT(scheme_gc_allocated_bytes(gc), 0);
  scheme_gc_free(gc);
}

int main(void) {
  test_integers();
  test_rationals();
  test_flonums_and_compnums();
  test_immediate_flonums();
  test_to_double();
  test_ratio_rounding_against_division();
  test_exact();
  test_inexact();
  test_round_trip();
  test_collection();
  return CHECK_DONE();
}
