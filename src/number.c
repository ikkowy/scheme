#include "number.h"

#include <math.h>

/* Allocates an immutable object of the given type and size. */
static scheme__object *allocate(scheme_gc *gc, scheme_type type, size_t size)
{
    scheme__object *obj = scheme_gc_allocate(gc, type, size);
    if (obj != NULL)
        obj->immutable = true;
    return obj;
}

/* Wraps b, which must not fit a fixnum, and frees it on failure. */
static bool wrap_bignum(scheme_gc *gc, bigint *b, scheme_value *out)
{
    scheme__bignum *n =
        (scheme__bignum *)allocate(gc, SCHEME_TYPE_BIGNUM, sizeof(*n));
    if (n == NULL) {
        bigint_free(b);
        return false;
    }
    n->value = b;
    scheme__gc_account(gc, bigint_memory_size(b));
    *out = scheme__value_of(&n->header);
    return true;
}

static bool is_in_fixnum_range(intmax_t n)
{
    return n >= SCHEME_FIXNUM_MIN && n <= SCHEME_FIXNUM_MAX;
}

bool scheme_make_integer(scheme_gc *gc, intmax_t n, scheme_value *out)
{
    if (is_in_fixnum_range(n)) {
        *out = scheme_make_fixnum((intptr_t)n);
        return true;
    }
    bigint *b = bigint_new();
    if (b == NULL)
        return false;
    bigint_set_int(b, n);
    return wrap_bignum(gc, b, out);
}

bool scheme_make_integer_from_bigint(scheme_gc *gc, bigint *b,
                                     scheme_value *out)
{
    if (bigint_is_int(b) && is_in_fixnum_range(bigint_get_int(b))) {
        *out = scheme_make_fixnum((intptr_t)bigint_get_int(b));
        bigint_free(b);
        return true;
    }
    return wrap_bignum(gc, b, out);
}

static bool make_ratnum(scheme_gc *gc, scheme_value numerator,
                        scheme_value denominator, scheme_value *out)
{
    SCHEME_GC_PROTECT(gc, numerator);
    SCHEME_GC_PROTECT(gc, denominator);
    scheme__ratnum *r =
        (scheme__ratnum *)allocate(gc, SCHEME_TYPE_RATNUM, sizeof(*r));
    SCHEME_GC_UNPROTECT(gc, denominator);
    SCHEME_GC_UNPROTECT(gc, numerator);
    if (r == NULL)
        return false;
    r->numerator = numerator;
    r->denominator = denominator;
    *out = scheme__value_of(&r->header);
    return true;
}

static bool make_compnum(scheme_gc *gc, scheme_value real, scheme_value imag,
                         scheme_value *out)
{
    SCHEME_GC_PROTECT(gc, real);
    SCHEME_GC_PROTECT(gc, imag);
    scheme__compnum *c =
        (scheme__compnum *)allocate(gc, SCHEME_TYPE_COMPNUM, sizeof(*c));
    SCHEME_GC_UNPROTECT(gc, imag);
    SCHEME_GC_UNPROTECT(gc, real);
    if (c == NULL)
        return false;
    c->real = real;
    c->imag = imag;
    *out = scheme__value_of(&c->header);
    return true;
}

bool scheme__new_bigints(bigint **b, size_t count)
{
    bool ok = true;
    for (size_t i = 0; i < count; i++) {
        b[i] = bigint_new();
        ok = ok && b[i] != NULL;
    }
    if (!ok)
        scheme__free_bigints(b, count);
    return ok;
}

void scheme__free_bigints(bigint **b, size_t count)
{
    for (size_t i = 0; i < count; i++) {
        bigint_free(b[i]);
        b[i] = NULL;
    }
}

static uintmax_t gcd_uintmax(uintmax_t a, uintmax_t b)
{
    while (b != 0) {
        uintmax_t t = a % b;
        a = b;
        b = t;
    }
    return a;
}

/* Builds the ratnum n/d, where d > 1 and both are coprime. */
static bool make_ratnum_from_ints(scheme_gc *gc, intmax_t n, intmax_t d,
                                  scheme_value *out)
{
    scheme_value num;
    if (!scheme_make_integer(gc, n, &num))
        return false;
    SCHEME_GC_PROTECT(gc, num);
    scheme_value den;
    bool ok = scheme_make_integer(gc, d, &den)
              && make_ratnum(gc, num, den, out);
    SCHEME_GC_UNPROTECT(gc, num);
    return ok;
}

/* Copies an exact integer into b. */
bool scheme__to_bigint(scheme_value v, bigint *b)
{
    if (scheme_is_fixnum(v)) {
        bigint_set_int(b, scheme_fixnum_value(v));
        return true;
    }
    return bigint_copy(b, scheme_bignum_value(v));
}

static bool is_one(const bigint *b)
{
    return bigint_is_int(b) && bigint_get_int(b) == 1;
}

/* Reduces n/d to lowest terms with d > 0. */
bool scheme__reduce(bigint *n, bigint *d)
{
    if (bigint_sign(d) < 0 && !(bigint_neg(n, n) && bigint_neg(d, d)))
        return false;
    bigint *g = bigint_new();
    bool ok = g != NULL && bigint_gcd(g, n, d)
              && bigint_divide_truncate(n, NULL, n, g)
              && bigint_divide_truncate(d, NULL, d, g);
    bigint_free(g);
    return ok;
}

/* Builds the ratnum or integer n/d from reduced bigints, freeing both. */
bool scheme__make_rational_from_bigints(scheme_gc *gc, bigint *n, bigint *d,
                                        scheme_value *out)
{
    if (is_one(d)) {
        bigint_free(d);
        return scheme_make_integer_from_bigint(gc, n, out);
    }
    scheme_value num;
    if (!scheme_make_integer_from_bigint(gc, n, &num)) {
        bigint_free(d);
        return false;
    }
    SCHEME_GC_PROTECT(gc, num);
    scheme_value den;
    bool ok = scheme_make_integer_from_bigint(gc, d, &den)
              && make_ratnum(gc, num, den, out);
    SCHEME_GC_UNPROTECT(gc, num);
    return ok;
}

bool scheme_make_rational(scheme_gc *gc, scheme_value numerator,
                          scheme_value denominator, scheme_value *out)
{
    assert(scheme_is_exact_integer(numerator));
    assert(scheme_is_exact_integer(denominator));
    assert(!scheme_is_eq(denominator, scheme_make_fixnum(0)));

    if (scheme_is_fixnum(numerator) && scheme_is_fixnum(denominator)) {
        /* Fixnums have fewer bits than intmax_t, so negation is safe. */
        intmax_t n = scheme_fixnum_value(numerator);
        intmax_t d = scheme_fixnum_value(denominator);
        if (d < 0) {
            n = -n;
            d = -d;
        }
        uintmax_t g = gcd_uintmax(n < 0 ? (uintmax_t)-n : (uintmax_t)n,
                                  (uintmax_t)d);
        n /= (intmax_t)g;
        d /= (intmax_t)g;
        if (d == 1)
            return scheme_make_integer(gc, n, out);
        return make_ratnum_from_ints(gc, n, d, out);
    }

    bigint *n = bigint_new(), *d = bigint_new();
    if (n == NULL || d == NULL || !scheme__to_bigint(numerator, n)
        || !scheme__to_bigint(denominator, d) || !scheme__reduce(n, d)) {
        bigint_free(n);
        bigint_free(d);
        return false;
    }
    return scheme__make_rational_from_bigints(gc, n, d, out);
}

bool scheme_make_flonum(scheme_gc *gc, double d, scheme_value *out)
{
    scheme__flonum *f =
        (scheme__flonum *)allocate(gc, SCHEME_TYPE_FLONUM, sizeof(*f));
    if (f == NULL)
        return false;
    f->value = d;
    *out = scheme__value_of(&f->header);
    return true;
}

/*
 * Computes n/d as a correctly rounded double, for n >= 0 and d > 0, with
 * round half to even, including subnormal results and overflow to infinity.
 */
bool scheme__ratio_to_double(const bigint *n, const bigint *d, double *out)
{
    if (bigint_sign(n) == 0) {
        *out = 0.0;
        return true;
    }
    /* n/d lies in [2^(e-1), 2^(e+1)). */
    long e = (long)bigint_bit_length(n) - (long)bigint_bit_length(d);
    if (e > 1025) {
        *out = HUGE_VAL;
        return true;
    }
    if (e < -1080) {
        *out = 0.0;
        return true;
    }

    /* q = floor(n * 2^k / d) has 55 or 56 bits. */
    long k = 55 - e;
    bigint *num = bigint_new(), *den = bigint_new();
    bigint *q = bigint_new(), *rem = bigint_new();
    bool ok = num != NULL && den != NULL && q != NULL && rem != NULL;
    if (ok && k >= 0)
        ok = bigint_shift_left(num, n, (size_t)k) && bigint_copy(den, d);
    else if (ok)
        ok = bigint_copy(num, n) && bigint_shift_left(den, d, (size_t)-k);
    ok = ok && bigint_divide_truncate(q, rem, num, den);
    uint64_t m = 0;
    bool sticky = false;
    if (ok) {
        m = (uint64_t)bigint_get_int(q);
        sticky = bigint_sign(rem) != 0;
    }
    bigint_free(num);
    bigint_free(den);
    bigint_free(q);
    bigint_free(rem);
    if (!ok)
        return false;

    /* Keep 53 bits, or fewer if the result is subnormal. */
    int len = 64;
    while (!(m >> (len - 1) & 1))
        len--;
    long exponent = len - 1 - k;
    long precision = exponent >= -1022 ? 53 : exponent + 1075;
    long drop = len - precision;
    if (drop > len + 1) {
        *out = 0.0;
        return true;
    }
    bool half = drop >= 1 && drop - 1 < 64 && (m >> (drop - 1) & 1);
    if (drop >= 2 && drop - 1 < 64)
        sticky = sticky || (m & (((uint64_t)1 << (drop - 1)) - 1)) != 0;
    m = drop < 64 ? m >> drop : 0;
    if (half && (sticky || (m & 1)))
        m++;
    *out = ldexp((double)m, (int)(drop - k));
    return true;
}

static bool is_negative_integer(scheme_value v)
{
    if (scheme_is_fixnum(v))
        return scheme_fixnum_value(v) < 0;
    return bigint_sign(scheme_bignum_value(v)) < 0;
}

bool scheme_real_to_double(scheme_value v, double *out)
{
    assert(scheme_is_real(v));
    if (scheme_is_fixnum(v)) {
        *out = (double)scheme_fixnum_value(v);
        return true;
    }
    if (scheme_is_flonum(v)) {
        *out = scheme_flonum_value(v);
        return true;
    }

    scheme_value numerator = v, denominator = scheme_make_fixnum(1);
    if (scheme_is_ratnum(v)) {
        numerator = scheme_ratnum_numerator(v);
        denominator = scheme_ratnum_denominator(v);
    }
    bigint *n = bigint_new(), *d = bigint_new();
    bool ok = n != NULL && d != NULL && scheme__to_bigint(numerator, n)
              && scheme__to_bigint(denominator, d) && bigint_abs(n, n)
              && scheme__ratio_to_double(n, d, out);
    bigint_free(n);
    bigint_free(d);
    if (ok && is_negative_integer(numerator))
        *out = -*out;
    return ok;
}

/* Converts a finite double to the exact rational with the same value. */
bool scheme__double_to_exact(scheme_gc *gc, double x, scheme_value *out)
{
    assert(isfinite(x));
    int e;
    double fraction = frexp(x, &e);
    /* x = mantissa * 2^(e - 53) with an integer mantissa. */
    intmax_t mantissa = (intmax_t)ldexp(fraction, 53);
    e -= 53;
    if (mantissa == 0) {
        *out = scheme_make_fixnum(0);
        return true;
    }

    bigint *n = bigint_new(), *d = bigint_new();
    if (n == NULL || d == NULL) {
        bigint_free(n);
        bigint_free(d);
        return false;
    }
    bigint_set_int(n, mantissa);
    bigint_set_int(d, 1);
    bool ok = e >= 0 ? bigint_shift_left(n, n, (size_t)e)
                     : bigint_shift_left(d, d, (size_t)-e)
                           && scheme__reduce(n, d);
    if (!ok) {
        bigint_free(n);
        bigint_free(d);
        return false;
    }
    return scheme__make_rational_from_bigints(gc, n, d, out);
}

static bool real_to_inexact(scheme_gc *gc, scheme_value v, scheme_value *out)
{
    if (scheme_is_flonum(v)) {
        *out = v;
        return true;
    }
    double d;
    return scheme_real_to_double(v, &d) && scheme_make_flonum(gc, d, out);
}

bool scheme_make_rectangular(scheme_gc *gc, scheme_value real,
                             scheme_value imag, scheme_value *out)
{
    assert(scheme_is_real(real) && scheme_is_real(imag));
    if (scheme_is_eq(imag, scheme_make_fixnum(0))) {
        *out = real;
        return true;
    }

    SCHEME_GC_PROTECT(gc, real);
    SCHEME_GC_PROTECT(gc, imag);
    bool ok = true;
    if (scheme_is_flonum(real) && !scheme_is_flonum(imag))
        ok = real_to_inexact(gc, imag, &imag);
    else if (scheme_is_flonum(imag) && !scheme_is_flonum(real))
        ok = real_to_inexact(gc, real, &real);
    ok = ok && make_compnum(gc, real, imag, out);
    SCHEME_GC_UNPROTECT(gc, imag);
    SCHEME_GC_UNPROTECT(gc, real);
    return ok;
}

static scheme_status status_of(bool ok)
{
    return ok ? SCHEME_OK : SCHEME_ERROR_OUT_OF_MEMORY;
}

scheme_status scheme_inexact(scheme_gc *gc, scheme_value z,
                             scheme_value *out)
{
    if (!scheme_is_number(z))
        return SCHEME_ERROR_WRONG_TYPE;
    if (!scheme_is_compnum(z))
        return status_of(real_to_inexact(gc, z, out));
    if (!scheme_is_exact(z)) {
        *out = z;
        return SCHEME_OK;
    }

    SCHEME_GC_PROTECT(gc, z);
    scheme_value real = scheme_false(), imag = scheme_false();
    SCHEME_GC_PROTECT(gc, real);
    bool ok = real_to_inexact(gc, scheme_compnum_real(z), &real)
              && real_to_inexact(gc, scheme_compnum_imag(z), &imag)
              && make_compnum(gc, real, imag, out);
    SCHEME_GC_UNPROTECT(gc, real);
    SCHEME_GC_UNPROTECT(gc, z);
    return status_of(ok);
}

scheme_status scheme_exact(scheme_gc *gc, scheme_value z, scheme_value *out)
{
    if (!scheme_is_number(z))
        return SCHEME_ERROR_WRONG_TYPE;
    if (scheme_is_exact(z)) {
        *out = z;
        return SCHEME_OK;
    }
    if (scheme_is_flonum(z)) {
        double x = scheme_flonum_value(z);
        if (!isfinite(x))
            return SCHEME_ERROR_OUT_OF_RANGE;
        return status_of(scheme__double_to_exact(gc, x, out));
    }
    double re = scheme_flonum_value(scheme_compnum_real(z));
    double im = scheme_flonum_value(scheme_compnum_imag(z));
    if (!isfinite(re) || !isfinite(im))
        return SCHEME_ERROR_OUT_OF_RANGE;

    SCHEME_GC_PROTECT(gc, z);
    scheme_value real = scheme_false(), imag = scheme_false();
    SCHEME_GC_PROTECT(gc, real);
    bool ok = scheme__double_to_exact(gc, re, &real)
              && scheme__double_to_exact(gc, im, &imag)
              && scheme_make_rectangular(gc, real, imag, out);
    SCHEME_GC_UNPROTECT(gc, real);
    SCHEME_GC_UNPROTECT(gc, z);
    return status_of(ok);
}
