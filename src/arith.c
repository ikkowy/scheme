#include "arith.h"

#include <complex.h>
#include <limits.h>
#include <math.h>

typedef enum { OP_ADD, OP_SUB, OP_MUL, OP_DIV } arith_op;

typedef enum {
    ROUND_FLOOR,
    ROUND_CEILING,
    ROUND_TRUNCATE,
    ROUND_NEAREST
} rounding;

typedef enum {
    FN_EXP,
    FN_LOG,
    FN_SIN,
    FN_COS,
    FN_TAN,
    FN_ASIN,
    FN_ACOS,
    FN_ATAN
} elementary_fn;

typedef scheme_status unary_impl(scheme_gc *gc, scheme_value a,
                                 scheme_value *out);
typedef scheme_status binary_impl(scheme_gc *gc, scheme_value a,
                                  scheme_value b, scheme_value *out);
typedef scheme_status pair_impl(scheme_gc *gc, scheme_value a,
                                scheme_value b, scheme_value out[2]);

static scheme_value fixnum(intptr_t n)
{
    return scheme_make_fixnum(n);
}

static bool is_exact_zero(scheme_value v)
{
    return scheme_is_eq(v, fixnum(0));
}

static scheme_status status_of(bool ok)
{
    return ok ? SCHEME_OK : SCHEME_ERROR_OUT_OF_MEMORY;
}

/*
 * The run_* functions protect the arguments, retry an operation once after
 * a collection if memory runs out, and only write outputs on success. A
 * collection can free memory held by bignums that are no longer reachable.
 */

static scheme_status run_unary(scheme_gc *gc, unary_impl *impl,
                               scheme_value a, scheme_value *out)
{
    scheme_value r = scheme_false();
    SCHEME_GC_PROTECT(gc, a);
    scheme_status s = impl(gc, a, &r);
    if (s == SCHEME_ERROR_OUT_OF_MEMORY) {
        scheme_gc_collect(gc);
        s = impl(gc, a, &r);
    }
    SCHEME_GC_UNPROTECT(gc, a);
    if (s == SCHEME_OK)
        *out = r;
    return s;
}

static scheme_status run_binary(scheme_gc *gc, binary_impl *impl,
                                scheme_value a, scheme_value b,
                                scheme_value *out)
{
    scheme_value args[2] = { a, b };
    scheme_value r = scheme_false();
    SCHEME_GC_PROTECT_ARRAY(gc, args);
    scheme_status s = impl(gc, a, b, &r);
    if (s == SCHEME_ERROR_OUT_OF_MEMORY) {
        scheme_gc_collect(gc);
        s = impl(gc, a, b, &r);
    }
    SCHEME_GC_UNPROTECT(gc, args);
    if (s == SCHEME_OK)
        *out = r;
    return s;
}

static scheme_status run_pair(scheme_gc *gc, pair_impl *impl, scheme_value a,
                              scheme_value b, scheme_value *out1,
                              scheme_value *out2)
{
    scheme_value args[2] = { a, b };
    scheme_value r[2] = { scheme_false(), scheme_false() };
    SCHEME_GC_PROTECT_ARRAY(gc, args);
    scheme_status s = impl(gc, a, b, r);
    if (s == SCHEME_ERROR_OUT_OF_MEMORY) {
        scheme_gc_collect(gc);
        s = impl(gc, a, b, r);
    }
    SCHEME_GC_UNPROTECT(gc, args);
    if (s == SCHEME_OK) {
        if (out1 != NULL)
            *out1 = r[0];
        if (out2 != NULL)
            *out2 = r[1];
    }
    return s;
}

/* Copies the numerator and denominator of an exact rational. */
static bool to_ratio(scheme_value v, bigint *n, bigint *d)
{
    if (scheme_is_ratnum(v)) {
        return scheme__to_bigint(scheme_ratnum_numerator(v), n)
               && scheme__to_bigint(scheme_ratnum_denominator(v), d);
    }
    bigint_set_int(d, 1);
    return scheme__to_bigint(v, n);
}

static int sign_of_int(intmax_t n)
{
    return (n > 0) - (n < 0);
}

/* The sign of an exact rational: -1, 0 or 1. */
static int exact_sign(scheme_value v)
{
    if (scheme_is_ratnum(v))
        v = scheme_ratnum_numerator(v);
    if (scheme_is_fixnum(v))
        return sign_of_int(scheme_fixnum_value(v));
    return sign_of_int(bigint_sign(scheme_bignum_value(v)));
}

static bool to_complex(scheme_value z, double complex *out)
{
    double re, im = 0.0;
    if (scheme_is_compnum(z)) {
        if (!scheme_real_to_double(scheme_compnum_real(z), &re)
            || !scheme_real_to_double(scheme_compnum_imag(z), &im))
            return false;
    } else if (!scheme_real_to_double(z, &re)) {
        return false;
    }
    *out = CMPLX(re, im);
    return true;
}

static scheme_status make_flonum(scheme_gc *gc, double x, scheme_value *out)
{
    return status_of(scheme_make_flonum(gc, x, out));
}

static scheme_status make_inexact_complex(scheme_gc *gc, double complex c,
                                          scheme_value *out)
{
    scheme_value t[2] = { scheme_false(), scheme_false() };
    SCHEME_GC_PROTECT_ARRAY(gc, t);
    bool ok = scheme_make_flonum(gc, creal(c), &t[0])
              && scheme_make_flonum(gc, cimag(c), &t[1])
              && scheme_make_rectangular(gc, t[0], t[1], out);
    SCHEME_GC_UNPROTECT(gc, t);
    return status_of(ok);
}

static void split(scheme_value z, scheme_value *re, scheme_value *im)
{
    if (scheme_is_compnum(z)) {
        *re = scheme_compnum_real(z);
        *im = scheme_compnum_imag(z);
    } else {
        *re = z;
        *im = fixnum(0);
    }
}

bool scheme_is_integer(scheme_value v)
{
    if (scheme_is_exact_integer(v))
        return true;
    if (!scheme_is_flonum(v))
        return false;
    double x = scheme_flonum_value(v);
    return isfinite(x) && floor(x) == x;
}

bool scheme_is_rational(scheme_value v)
{
    return scheme_is_exact_rational(v)
           || (scheme_is_flonum(v) && isfinite(scheme_flonum_value(v)));
}

/* Whether some part of z is a flonum that satisfies the predicate. */
static bool any_part(scheme_value z, int (*predicate)(double))
{
    assert(scheme_is_number(z));
    scheme_value re, im;
    split(z, &re, &im);
    return (scheme_is_flonum(re) && predicate(scheme_flonum_value(re)))
           || (scheme_is_flonum(im) && predicate(scheme_flonum_value(im)));
}

static int is_nan_double(double x)
{
    return isnan(x);
}

static int is_inf_double(double x)
{
    return isinf(x);
}

bool scheme_is_nan(scheme_value z)
{
    return any_part(z, is_nan_double);
}

bool scheme_is_infinite(scheme_value z)
{
    return any_part(z, is_inf_double);
}

bool scheme_is_finite(scheme_value z)
{
    return !scheme_is_nan(z) && !scheme_is_infinite(z);
}

static bool is_real_zero(scheme_value x)
{
    if (scheme_is_flonum(x))
        return scheme_flonum_value(x) == 0.0;
    return is_exact_zero(x);
}

bool scheme_is_zero(scheme_value z)
{
    assert(scheme_is_number(z));
    scheme_value re, im;
    split(z, &re, &im);
    return is_real_zero(re) && is_real_zero(im);
}

bool scheme_is_positive(scheme_value x)
{
    assert(scheme_is_real(x));
    if (scheme_is_flonum(x))
        return scheme_flonum_value(x) > 0.0;
    return exact_sign(x) > 0;
}

bool scheme_is_negative(scheme_value x)
{
    assert(scheme_is_real(x));
    if (scheme_is_flonum(x))
        return scheme_flonum_value(x) < 0.0;
    return exact_sign(x) < 0;
}

bool scheme_is_odd(scheme_value n)
{
    assert(scheme_is_integer(n));
    if (scheme_is_fixnum(n))
        return scheme_fixnum_value(n) & 1;
    if (scheme_is_bignum(n))
        return !bigint_is_even(scheme_bignum_value(n));
    return fmod(scheme_flonum_value(n), 2.0) != 0.0;
}

bool scheme_is_even(scheme_value n)
{
    return !scheme_is_odd(n);
}

/* Compares exact rationals. */
static bool exact_compare(scheme_value a, scheme_value b, int *out)
{
    if (scheme_is_fixnum(a) && scheme_is_fixnum(b)) {
        intptr_t x = scheme_fixnum_value(a), y = scheme_fixnum_value(b);
        *out = (x > y) - (x < y);
        return true;
    }
    int sa = exact_sign(a), sb = exact_sign(b);
    if (sa != sb) {
        *out = (sa > sb) - (sa < sb);
        return true;
    }
    if (scheme_is_exact_integer(a) && scheme_is_exact_integer(b)) {
        /* A bignum is larger in magnitude than any fixnum. */
        if (scheme_is_fixnum(a))
            *out = -sb;
        else if (scheme_is_fixnum(b))
            *out = sa;
        else
            *out = sign_of_int(bigint_compare(scheme_bignum_value(a),
                                              scheme_bignum_value(b)));
        return true;
    }
    bigint *t[4];
    if (!scheme__new_bigints(t, 4))
        return false;
    bool ok = to_ratio(a, t[0], t[1]) && to_ratio(b, t[2], t[3])
              && bigint_mul(t[0], t[0], t[3]) && bigint_mul(t[2], t[2], t[1]);
    if (ok)
        *out = sign_of_int(bigint_compare(t[0], t[2]));
    scheme__free_bigints(t, 4);
    return ok;
}

static scheme_order compare_doubles(double x, double y)
{
    if (x < y)
        return SCHEME_ORDER_LESS;
    if (x > y)
        return SCHEME_ORDER_GREATER;
    if (x == y)
        return SCHEME_ORDER_EQUAL;
    return SCHEME_ORDER_UNORDERED;
}

/* Doubles represent all integers up to this magnitude exactly. */
#define EXACT_DOUBLE_LIMIT ((intptr_t)1 << 53)

static scheme_status compare_impl(scheme_gc *gc, scheme_value a,
                                  scheme_value b, scheme_order *out)
{
    if (!scheme_is_real(a) || !scheme_is_real(b))
        return SCHEME_ERROR_WRONG_TYPE;
    int c;
    if (!scheme_is_flonum(a) && !scheme_is_flonum(b)) {
        if (!exact_compare(a, b, &c))
            return SCHEME_ERROR_OUT_OF_MEMORY;
        *out = (scheme_order)c;
        return SCHEME_OK;
    }
    if (scheme_is_flonum(a) && scheme_is_flonum(b)) {
        *out = compare_doubles(scheme_flonum_value(a), scheme_flonum_value(b));
        return SCHEME_OK;
    }

    /* Compare the flonum f with the exact e, then undo a swap. */
    bool swapped = scheme_is_flonum(b);
    scheme_value f = swapped ? b : a, e = swapped ? a : b;
    double x = scheme_flonum_value(f);
    scheme_order order;
    if (isnan(x)) {
        *out = SCHEME_ORDER_UNORDERED;
        return SCHEME_OK;
    }
    if (isinf(x)) {
        order = x > 0 ? SCHEME_ORDER_GREATER : SCHEME_ORDER_LESS;
    } else if (scheme_is_fixnum(e)
               && scheme_fixnum_value(e) <= EXACT_DOUBLE_LIMIT
               && scheme_fixnum_value(e) >= -EXACT_DOUBLE_LIMIT) {
        order = compare_doubles(x, (double)scheme_fixnum_value(e));
    } else {
        scheme_value exact;
        if (!scheme__double_to_exact(gc, x, &exact)
            || !exact_compare(exact, e, &c))
            return SCHEME_ERROR_OUT_OF_MEMORY;
        order = (scheme_order)c;
    }
    *out = swapped ? (scheme_order)-order : order;
    return SCHEME_OK;
}

scheme_status scheme_compare(scheme_gc *gc, scheme_value x, scheme_value y,
                             scheme_order *out)
{
    scheme_value args[2] = { x, y };
    SCHEME_GC_PROTECT_ARRAY(gc, args);
    scheme_status s = compare_impl(gc, x, y, out);
    if (s == SCHEME_ERROR_OUT_OF_MEMORY) {
        scheme_gc_collect(gc);
        s = compare_impl(gc, x, y, out);
    }
    SCHEME_GC_UNPROTECT(gc, args);
    return s;
}

scheme_status scheme_number_equal(scheme_gc *gc, scheme_value z1,
                                  scheme_value z2, bool *out)
{
    if (!scheme_is_number(z1) || !scheme_is_number(z2))
        return SCHEME_ERROR_WRONG_TYPE;
    scheme_value args[2] = { z1, z2 };
    SCHEME_GC_PROTECT_ARRAY(gc, args);
    scheme_value r1, i1, r2, i2;
    split(z1, &r1, &i1);
    split(z2, &r2, &i2);
    scheme_order real_order, imag_order = SCHEME_ORDER_EQUAL;
    scheme_status s = scheme_compare(gc, r1, r2, &real_order);
    if (s == SCHEME_OK && real_order == SCHEME_ORDER_EQUAL)
        s = scheme_compare(gc, i1, i2, &imag_order);
    SCHEME_GC_UNPROTECT(gc, args);
    if (s == SCHEME_OK)
        *out = real_order == SCHEME_ORDER_EQUAL
               && imag_order == SCHEME_ORDER_EQUAL;
    return s;
}

static scheme_status exact_arith(scheme_gc *gc, arith_op op, scheme_value a,
                                 scheme_value b, scheme_value *out)
{
    if (scheme_is_fixnum(a) && scheme_is_fixnum(b)) {
        /* Fixnums have fewer bits than intmax_t, so only * can overflow. */
        intmax_t x = scheme_fixnum_value(a), y = scheme_fixnum_value(b), r;
        switch (op) {
        case OP_ADD:
            return status_of(scheme_make_integer(gc, x + y, out));
        case OP_SUB:
            return status_of(scheme_make_integer(gc, x - y, out));
        case OP_MUL:
            if (!__builtin_mul_overflow(x, y, &r))
                return status_of(scheme_make_integer(gc, r, out));
            break;
        case OP_DIV:
            return status_of(scheme_make_rational(gc, a, b, out));
        }
    }
    bool integers = scheme_is_exact_integer(a) && scheme_is_exact_integer(b);
    if (op == OP_DIV && integers)
        return status_of(scheme_make_rational(gc, a, b, out));

    /* a/b op c/d, written as an/ad op bn/bd. */
    bigint *t[6];
    if (!scheme__new_bigints(t, 6))
        return SCHEME_ERROR_OUT_OF_MEMORY;
    bigint *an = t[0], *ad = t[1], *bn = t[2], *bd = t[3];
    bigint *n = t[4], *d = t[5];
    bool ok = to_ratio(a, an, ad) && to_ratio(b, bn, bd);
    switch (op) {
    case OP_ADD:
    case OP_SUB:
        ok = ok && bigint_mul(n, an, bd) && bigint_mul(bn, bn, ad)
             && (op == OP_ADD ? bigint_add(n, n, bn) : bigint_sub(n, n, bn))
             && bigint_mul(d, ad, bd);
        break;
    case OP_MUL:
        ok = ok && bigint_mul(n, an, bn) && bigint_mul(d, ad, bd);
        break;
    case OP_DIV:
        ok = ok && bigint_mul(n, an, bd) && bigint_mul(d, ad, bn);
        break;
    }
    if (!integers)
        ok = ok && scheme__reduce(n, d);
    t[4] = t[5] = NULL;
    scheme__free_bigints(t, 6);
    if (!ok) {
        bigint_free(n);
        bigint_free(d);
        return SCHEME_ERROR_OUT_OF_MEMORY;
    }
    return status_of(scheme__make_rational_from_bigints(gc, n, d, out));
}

static scheme_status real_arith(scheme_gc *gc, arith_op op, scheme_value a,
                                scheme_value b, scheme_value *out)
{
    if (!scheme_is_flonum(a) && !scheme_is_flonum(b))
        return exact_arith(gc, op, a, b, out);
    double x, y, r = 0.0;
    if (!scheme_real_to_double(a, &x) || !scheme_real_to_double(b, &y))
        return SCHEME_ERROR_OUT_OF_MEMORY;
    switch (op) {
    case OP_ADD:
        r = x + y;
        break;
    case OP_SUB:
        r = x - y;
        break;
    case OP_MUL:
        r = x * y;
        break;
    case OP_DIV:
        r = x / y;
        break;
    }
    return make_flonum(gc, r, out);
}

/* (ar op br) + (ai op bi)i */
static scheme_status componentwise(scheme_gc *gc, arith_op op,
                                   scheme_value ar, scheme_value ai,
                                   scheme_value br, scheme_value bi,
                                   scheme_value *out)
{
    scheme_value t[2] = { fixnum(0), fixnum(0) };
    SCHEME_GC_PROTECT_ARRAY(gc, t);
    scheme_status s = real_arith(gc, op, ar, br, &t[0]);
    if (s == SCHEME_OK)
        s = real_arith(gc, op, ai, bi, &t[1]);
    if (s == SCHEME_OK)
        s = status_of(scheme_make_rectangular(gc, t[0], t[1], out));
    SCHEME_GC_UNPROTECT(gc, t);
    return s;
}

/* a*b op c*d */
static scheme_status multiply_both(scheme_gc *gc, arith_op op,
                                   scheme_value a, scheme_value b,
                                   scheme_value c, scheme_value d,
                                   scheme_value *out)
{
    scheme_value t[2] = { fixnum(0), fixnum(0) };
    SCHEME_GC_PROTECT_ARRAY(gc, t);
    scheme_status s = real_arith(gc, OP_MUL, a, b, &t[0]);
    if (s == SCHEME_OK)
        s = real_arith(gc, OP_MUL, c, d, &t[1]);
    if (s == SCHEME_OK)
        s = real_arith(gc, op, t[0], t[1], out);
    SCHEME_GC_UNPROTECT(gc, t);
    return s;
}

/* Multiplies or divides two exact compnums. */
static scheme_status exact_complex_arith(scheme_gc *gc, arith_op op,
                                         scheme_value a, scheme_value b,
                                         scheme_value *out)
{
    scheme_value ar, ai, br, bi;
    split(a, &ar, &ai);
    split(b, &br, &bi);
    scheme_value t[3] = { fixnum(0), fixnum(0), fixnum(0) };
    SCHEME_GC_PROTECT_ARRAY(gc, t);
    scheme_status s;
    if (op == OP_MUL) {
        s = multiply_both(gc, OP_SUB, ar, br, ai, bi, &t[0]);
        if (s == SCHEME_OK)
            s = multiply_both(gc, OP_ADD, ar, bi, ai, br, &t[1]);
    } else {
        /* (ar + ai i)(br - bi i) / (br^2 + bi^2) */
        s = multiply_both(gc, OP_ADD, br, br, bi, bi, &t[2]);
        if (s == SCHEME_OK)
            s = multiply_both(gc, OP_ADD, ar, br, ai, bi, &t[0]);
        if (s == SCHEME_OK)
            s = real_arith(gc, OP_DIV, t[0], t[2], &t[0]);
        if (s == SCHEME_OK)
            s = multiply_both(gc, OP_SUB, ai, br, ar, bi, &t[1]);
        if (s == SCHEME_OK)
            s = real_arith(gc, OP_DIV, t[1], t[2], &t[1]);
    }
    if (s == SCHEME_OK)
        s = status_of(scheme_make_rectangular(gc, t[0], t[1], out));
    SCHEME_GC_UNPROTECT(gc, t);
    return s;
}

static scheme_status complex_arith(scheme_gc *gc, arith_op op,
                                   scheme_value a, scheme_value b,
                                   scheme_value *out)
{
    scheme_value ar, ai, br, bi;
    split(a, &ar, &ai);
    split(b, &br, &bi);
    if (op == OP_ADD || op == OP_SUB)
        return componentwise(gc, op, ar, ai, br, bi, out);
    if (op == OP_MUL && !scheme_is_compnum(a))
        return componentwise(gc, op, a, a, br, bi, out);
    if (!scheme_is_compnum(b))
        return componentwise(gc, op, ar, ai, b, b, out);
    if (scheme_is_exact(a) && scheme_is_exact(b))
        return exact_complex_arith(gc, op, a, b, out);

    double complex x, y;
    if (!to_complex(a, &x) || !to_complex(b, &y))
        return SCHEME_ERROR_OUT_OF_MEMORY;
    return make_inexact_complex(gc, op == OP_MUL ? x * y : x / y, out);
}

static scheme_status arith(scheme_gc *gc, arith_op op, scheme_value a,
                           scheme_value b, scheme_value *out)
{
    if (!scheme_is_number(a) || !scheme_is_number(b))
        return SCHEME_ERROR_WRONG_TYPE;
    if (op == OP_DIV && is_exact_zero(b))
        return SCHEME_ERROR_DIVISION_BY_ZERO;
    if (!scheme_is_compnum(a) && !scheme_is_compnum(b))
        return real_arith(gc, op, a, b, out);
    return complex_arith(gc, op, a, b, out);
}

static scheme_status add_impl(scheme_gc *gc, scheme_value a, scheme_value b,
                              scheme_value *out)
{
    return arith(gc, OP_ADD, a, b, out);
}

static scheme_status sub_impl(scheme_gc *gc, scheme_value a, scheme_value b,
                              scheme_value *out)
{
    return arith(gc, OP_SUB, a, b, out);
}

static scheme_status mul_impl(scheme_gc *gc, scheme_value a, scheme_value b,
                              scheme_value *out)
{
    return arith(gc, OP_MUL, a, b, out);
}

static scheme_status div_impl(scheme_gc *gc, scheme_value a, scheme_value b,
                              scheme_value *out)
{
    return arith(gc, OP_DIV, a, b, out);
}

scheme_status scheme_add(scheme_gc *gc, scheme_value z1, scheme_value z2,
                         scheme_value *out)
{
    return run_binary(gc, add_impl, z1, z2, out);
}

scheme_status scheme_subtract(scheme_gc *gc, scheme_value z1, scheme_value z2,
                              scheme_value *out)
{
    return run_binary(gc, sub_impl, z1, z2, out);
}

scheme_status scheme_multiply(scheme_gc *gc, scheme_value z1, scheme_value z2,
                              scheme_value *out)
{
    return run_binary(gc, mul_impl, z1, z2, out);
}

scheme_status scheme_divide(scheme_gc *gc, scheme_value z1, scheme_value z2,
                            scheme_value *out)
{
    return run_binary(gc, div_impl, z1, z2, out);
}

static scheme_status negate_impl(scheme_gc *gc, scheme_value z,
                                 scheme_value *out)
{
    if (!scheme_is_number(z))
        return SCHEME_ERROR_WRONG_TYPE;
    if (scheme_is_flonum(z))
        return make_flonum(gc, -scheme_flonum_value(z), out);
    if (!scheme_is_compnum(z))
        return exact_arith(gc, OP_SUB, fixnum(0), z, out);

    scheme_value t[2] = { fixnum(0), fixnum(0) };
    SCHEME_GC_PROTECT_ARRAY(gc, t);
    scheme_status s = negate_impl(gc, scheme_compnum_real(z), &t[0]);
    if (s == SCHEME_OK)
        s = negate_impl(gc, scheme_compnum_imag(z), &t[1]);
    if (s == SCHEME_OK)
        s = status_of(scheme_make_rectangular(gc, t[0], t[1], out));
    SCHEME_GC_UNPROTECT(gc, t);
    return s;
}

scheme_status scheme_negate(scheme_gc *gc, scheme_value z, scheme_value *out)
{
    return run_unary(gc, negate_impl, z, out);
}

scheme_status scheme_square(scheme_gc *gc, scheme_value z, scheme_value *out)
{
    return run_binary(gc, mul_impl, z, z, out);
}

static scheme_status abs_impl(scheme_gc *gc, scheme_value x,
                              scheme_value *out)
{
    if (!scheme_is_real(x))
        return SCHEME_ERROR_WRONG_TYPE;
    if (scheme_is_flonum(x)) {
        double d = scheme_flonum_value(x);
        if (!signbit(d)) {
            *out = x;
            return SCHEME_OK;
        }
        return make_flonum(gc, -d, out);
    }
    if (exact_sign(x) >= 0) {
        *out = x;
        return SCHEME_OK;
    }
    return exact_arith(gc, OP_SUB, fixnum(0), x, out);
}

scheme_status scheme_abs(scheme_gc *gc, scheme_value x, scheme_value *out)
{
    return run_unary(gc, abs_impl, x, out);
}

static scheme_status extremum(scheme_gc *gc, scheme_value a, scheme_value b,
                              bool maximum, scheme_value *out)
{
    scheme_order order;
    scheme_status s = compare_impl(gc, a, b, &order);
    if (s != SCHEME_OK)
        return s;
    scheme_value r;
    if (order == SCHEME_ORDER_UNORDERED)
        r = scheme_is_flonum(a) && isnan(scheme_flonum_value(a)) ? a : b;
    else
        r = (order == SCHEME_ORDER_GREATER) == maximum ? a : b;
    if (scheme_is_flonum(a) || scheme_is_flonum(b))
        return scheme_inexact(gc, r, out);
    *out = r;
    return SCHEME_OK;
}

static scheme_status max_impl(scheme_gc *gc, scheme_value a, scheme_value b,
                              scheme_value *out)
{
    return extremum(gc, a, b, true, out);
}

static scheme_status min_impl(scheme_gc *gc, scheme_value a, scheme_value b,
                              scheme_value *out)
{
    return extremum(gc, a, b, false, out);
}

scheme_status scheme_max(scheme_gc *gc, scheme_value x, scheme_value y,
                         scheme_value *out)
{
    return run_binary(gc, max_impl, x, y, out);
}

scheme_status scheme_min(scheme_gc *gc, scheme_value x, scheme_value y,
                         scheme_value *out)
{
    return run_binary(gc, min_impl, x, y, out);
}

/* Converts both arguments to exact, applies impl and makes it inexact. */
static scheme_status via_exact(scheme_gc *gc, binary_impl *impl,
                               scheme_value a, scheme_value b,
                               scheme_value *out)
{
    scheme_value t[3] = { a, b, fixnum(0) };
    SCHEME_GC_PROTECT_ARRAY(gc, t);
    scheme_status s = scheme_exact(gc, a, &t[0]);
    if (s == SCHEME_OK)
        s = scheme_exact(gc, b, &t[1]);
    if (s == SCHEME_OK)
        s = impl(gc, t[0], t[1], &t[2]);
    if (s == SCHEME_OK)
        s = scheme_inexact(gc, t[2], out);
    SCHEME_GC_UNPROTECT(gc, t);
    return s;
}

static scheme_status divide_impl(scheme_gc *gc, scheme_value a,
                                 scheme_value b, bool floored,
                                 scheme_value out[2])
{
    if (!scheme_is_integer(a) || !scheme_is_integer(b))
        return SCHEME_ERROR_WRONG_TYPE;
    if (is_exact_zero(b))
        return SCHEME_ERROR_DIVISION_BY_ZERO;

    scheme_value t[2] = { fixnum(0), fixnum(0) };
    SCHEME_GC_PROTECT_ARRAY(gc, t);
    bool ok;
    if (scheme_is_flonum(a) || scheme_is_flonum(b)) {
        double x, y;
        ok = scheme_real_to_double(a, &x) && scheme_real_to_double(b, &y);
        if (ok) {
            double r = fmod(x, y);
            if (floored && r != 0.0 && (r < 0.0) != (y < 0.0))
                r += y;
            ok = scheme_make_flonum(gc, round((x - r) / y), &t[0])
                 && scheme_make_flonum(gc, r, &t[1]);
        }
    } else if (scheme_is_fixnum(a) && scheme_is_fixnum(b)) {
        intmax_t x = scheme_fixnum_value(a), y = scheme_fixnum_value(b);
        intmax_t q = x / y, r = x % y;
        if (floored && r != 0 && (r < 0) != (y < 0)) {
            q--;
            r += y;
        }
        ok = scheme_make_integer(gc, q, &t[0])
             && scheme_make_integer(gc, r, &t[1]);
    } else {
        bigint *n[4];
        ok = scheme__new_bigints(n, 4);
        bigint *x = n[0], *y = n[1], *q = n[2], *r = n[3];
        ok = ok && scheme__to_bigint(a, x) && scheme__to_bigint(b, y)
             && bigint_divide_truncate(q, r, x, y);
        if (ok && floored && bigint_sign(r) != 0
            && (bigint_sign(r) < 0) != (bigint_sign(y) < 0)) {
            bigint_set_int(x, 1);
            ok = bigint_sub(q, q, x) && bigint_add(r, r, y);
        }
        if (ok) {
            n[2] = n[3] = NULL;
            scheme__free_bigints(n, 4);
            ok = scheme_make_integer_from_bigint(gc, q, &t[0]);
            if (ok)
                ok = scheme_make_integer_from_bigint(gc, r, &t[1]);
            else
                bigint_free(r);
        } else {
            scheme__free_bigints(n, 4);
        }
    }
    if (ok) {
        out[0] = t[0];
        out[1] = t[1];
    }
    SCHEME_GC_UNPROTECT(gc, t);
    return status_of(ok);
}

static scheme_status floor_divide_impl(scheme_gc *gc, scheme_value a,
                                       scheme_value b, scheme_value out[2])
{
    return divide_impl(gc, a, b, true, out);
}

static scheme_status truncate_divide_impl(scheme_gc *gc, scheme_value a,
                                          scheme_value b,
                                          scheme_value out[2])
{
    return divide_impl(gc, a, b, false, out);
}

scheme_status scheme_floor_divide(scheme_gc *gc, scheme_value n1,
                                  scheme_value n2, scheme_value *quotient,
                                  scheme_value *remainder)
{
    return run_pair(gc, floor_divide_impl, n1, n2, quotient, remainder);
}

scheme_status scheme_truncate_divide(scheme_gc *gc, scheme_value n1,
                                     scheme_value n2, scheme_value *quotient,
                                     scheme_value *remainder)
{
    return run_pair(gc, truncate_divide_impl, n1, n2, quotient, remainder);
}

static uintmax_t magnitude_of(intmax_t n)
{
    return n < 0 ? -(uintmax_t)n : (uintmax_t)n;
}

static scheme_status gcd_impl(scheme_gc *gc, scheme_value a, scheme_value b,
                              scheme_value *out)
{
    if (!scheme_is_integer(a) || !scheme_is_integer(b))
        return SCHEME_ERROR_WRONG_TYPE;
    if (scheme_is_flonum(a) || scheme_is_flonum(b))
        return via_exact(gc, gcd_impl, a, b, out);
    if (scheme_is_fixnum(a) && scheme_is_fixnum(b)) {
        uintmax_t x = magnitude_of(scheme_fixnum_value(a));
        uintmax_t y = magnitude_of(scheme_fixnum_value(b));
        while (y != 0) {
            uintmax_t r = x % y;
            x = y;
            y = r;
        }
        return status_of(scheme_make_integer(gc, (intmax_t)x, out));
    }
    bigint *n[3];
    if (!scheme__new_bigints(n, 3))
        return SCHEME_ERROR_OUT_OF_MEMORY;
    bigint *g = n[2];
    bool ok = scheme__to_bigint(a, n[0]) && scheme__to_bigint(b, n[1])
              && bigint_gcd(g, n[0], n[1]);
    n[2] = NULL;
    scheme__free_bigints(n, 3);
    if (!ok) {
        bigint_free(g);
        return SCHEME_ERROR_OUT_OF_MEMORY;
    }
    return status_of(scheme_make_integer_from_bigint(gc, g, out));
}

scheme_status scheme_gcd(scheme_gc *gc, scheme_value n1, scheme_value n2,
                         scheme_value *out)
{
    return run_binary(gc, gcd_impl, n1, n2, out);
}

static scheme_status lcm_impl(scheme_gc *gc, scheme_value a, scheme_value b,
                              scheme_value *out)
{
    if (!scheme_is_integer(a) || !scheme_is_integer(b))
        return SCHEME_ERROR_WRONG_TYPE;
    if (scheme_is_flonum(a) || scheme_is_flonum(b))
        return via_exact(gc, lcm_impl, a, b, out);
    if (is_exact_zero(a) || is_exact_zero(b)) {
        *out = fixnum(0);
        return SCHEME_OK;
    }
    /* |a / gcd(a, b) * b| */
    bigint *n[4];
    if (!scheme__new_bigints(n, 4))
        return SCHEME_ERROR_OUT_OF_MEMORY;
    bigint *r = n[3];
    bool ok = scheme__to_bigint(a, n[0]) && scheme__to_bigint(b, n[1])
              && bigint_gcd(n[2], n[0], n[1])
              && bigint_divide_truncate(r, NULL, n[0], n[2])
              && bigint_mul(r, r, n[1]) && bigint_abs(r, r);
    n[3] = NULL;
    scheme__free_bigints(n, 4);
    if (!ok) {
        bigint_free(r);
        return SCHEME_ERROR_OUT_OF_MEMORY;
    }
    return status_of(scheme_make_integer_from_bigint(gc, r, out));
}

scheme_status scheme_lcm(scheme_gc *gc, scheme_value n1, scheme_value n2,
                         scheme_value *out)
{
    return run_binary(gc, lcm_impl, n1, n2, out);
}

static scheme_status ratio_part(scheme_gc *gc, scheme_value q,
                                bool numerator, scheme_value *out);

static scheme_status numerator_of(scheme_gc *gc, scheme_value q,
                                  scheme_value unused, scheme_value *out)
{
    (void)unused;
    return ratio_part(gc, q, true, out);
}

static scheme_status denominator_of(scheme_gc *gc, scheme_value q,
                                    scheme_value unused, scheme_value *out)
{
    (void)unused;
    return ratio_part(gc, q, false, out);
}

static scheme_status ratio_part(scheme_gc *gc, scheme_value q,
                                bool numerator, scheme_value *out)
{
    if (!scheme_is_rational(q))
        return SCHEME_ERROR_WRONG_TYPE;
    if (scheme_is_flonum(q)) {
        return via_exact(gc, numerator ? numerator_of : denominator_of, q,
                         fixnum(0), out);
    }
    if (scheme_is_ratnum(q))
        *out = numerator ? scheme_ratnum_numerator(q)
                         : scheme_ratnum_denominator(q);
    else
        *out = numerator ? q : fixnum(1);
    return SCHEME_OK;
}

static scheme_status numerator_impl(scheme_gc *gc, scheme_value q,
                                    scheme_value *out)
{
    return ratio_part(gc, q, true, out);
}

static scheme_status denominator_impl(scheme_gc *gc, scheme_value q,
                                      scheme_value *out)
{
    return ratio_part(gc, q, false, out);
}

scheme_status scheme_numerator(scheme_gc *gc, scheme_value q,
                               scheme_value *out)
{
    return run_unary(gc, numerator_impl, q, out);
}

scheme_status scheme_denominator(scheme_gc *gc, scheme_value q,
                                 scheme_value *out)
{
    return run_unary(gc, denominator_impl, q, out);
}

static double round_half_even(double x)
{
    if (fabs(x - trunc(x)) == 0.5)
        return 2.0 * round(x / 2.0);
    return round(x);
}

static scheme_status round_impl(scheme_gc *gc, scheme_value x, rounding mode,
                                scheme_value *out)
{
    if (!scheme_is_real(x))
        return SCHEME_ERROR_WRONG_TYPE;
    if (scheme_is_exact_integer(x)) {
        *out = x;
        return SCHEME_OK;
    }
    if (scheme_is_flonum(x)) {
        double d = scheme_flonum_value(x), r = d;
        switch (mode) {
        case ROUND_FLOOR:
            r = floor(d);
            break;
        case ROUND_CEILING:
            r = ceil(d);
            break;
        case ROUND_TRUNCATE:
            r = trunc(d);
            break;
        case ROUND_NEAREST:
            r = round_half_even(d);
            break;
        }
        if (r == d || isnan(d)) {
            *out = x;
            return SCHEME_OK;
        }
        return make_flonum(gc, r, out);
    }

    /* x = n/d = q + r/d with 0 < r < d after flooring. */
    bigint *b[5];
    if (!scheme__new_bigints(b, 5))
        return SCHEME_ERROR_OUT_OF_MEMORY;
    bigint *n = b[0], *d = b[1], *q = b[2], *r = b[3], *one = b[4];
    bigint_set_int(one, 1);
    bool ok = to_ratio(x, n, d) && bigint_divide_truncate(q, r, n, d);
    if (ok && bigint_sign(r) < 0)
        ok = bigint_sub(q, q, one) && bigint_add(r, r, d);
    bool up = false;
    switch (mode) {
    case ROUND_FLOOR:
        break;
    case ROUND_CEILING:
        up = true;
        break;
    case ROUND_TRUNCATE:
        up = bigint_sign(n) < 0;
        break;
    case ROUND_NEAREST:
        if (ok && (ok = bigint_shift_left(r, r, 1))) {
            int c = bigint_compare(r, d);
            up = c > 0 || (c == 0 && !bigint_is_even(q));
        }
        break;
    }
    if (ok && up)
        ok = bigint_add(q, q, one);
    b[2] = NULL;
    scheme__free_bigints(b, 5);
    if (!ok) {
        bigint_free(q);
        return SCHEME_ERROR_OUT_OF_MEMORY;
    }
    return status_of(scheme_make_integer_from_bigint(gc, q, out));
}

static scheme_status floor_impl(scheme_gc *gc, scheme_value x,
                                scheme_value *out)
{
    return round_impl(gc, x, ROUND_FLOOR, out);
}

static scheme_status ceiling_impl(scheme_gc *gc, scheme_value x,
                                  scheme_value *out)
{
    return round_impl(gc, x, ROUND_CEILING, out);
}

static scheme_status truncate_impl(scheme_gc *gc, scheme_value x,
                                   scheme_value *out)
{
    return round_impl(gc, x, ROUND_TRUNCATE, out);
}

static scheme_status nearest_impl(scheme_gc *gc, scheme_value x,
                                  scheme_value *out)
{
    return round_impl(gc, x, ROUND_NEAREST, out);
}

scheme_status scheme_floor(scheme_gc *gc, scheme_value x, scheme_value *out)
{
    return run_unary(gc, floor_impl, x, out);
}

scheme_status scheme_ceiling(scheme_gc *gc, scheme_value x,
                             scheme_value *out)
{
    return run_unary(gc, ceiling_impl, x, out);
}

scheme_status scheme_truncate(scheme_gc *gc, scheme_value x,
                              scheme_value *out)
{
    return run_unary(gc, truncate_impl, x, out);
}

scheme_status scheme_round(scheme_gc *gc, scheme_value x, scheme_value *out)
{
    return run_unary(gc, nearest_impl, x, out);
}

/*
 * The simplest rational in [lo, hi] for exact lo <= hi, found through the
 * continued fraction expansion of the interval.
 */
static scheme_status simplest_rational(scheme_gc *gc, scheme_value lo,
                                       scheme_value hi, scheme_value *out)
{
    int sl = exact_sign(lo), sh = exact_sign(hi);
    if (sl <= 0 && sh >= 0) {
        *out = fixnum(0);
        return SCHEME_OK;
    }
    bool negative = sh < 0;

    bigint *b[12];
    if (!scheme__new_bigints(b, 12))
        return SCHEME_ERROR_OUT_OF_MEMORY;
    bigint *ln = b[0], *ld = b[1], *hn = b[2], *hd = b[3];
    bigint *lq = b[4], *lr = b[5], *hq = b[6], *hr = b[7];
    bigint *p0 = b[8], *p1 = b[9], *q0 = b[10], *q1 = b[11];
    bool ok = negative ? to_ratio(hi, ln, ld) && to_ratio(lo, hn, hd)
                             && bigint_neg(ln, ln) && bigint_neg(hn, hn)
                       : to_ratio(lo, ln, ld) && to_ratio(hi, hn, hd);

    /* p1/q1 is the current convergent, p0/q0 the one before it. */
    bigint_set_int(p0, 0);
    bigint_set_int(p1, 1);
    bigint_set_int(q0, 1);
    bigint_set_int(q1, 0);
    bool done = false;
    while (ok && !done) {
        ok = bigint_divide_truncate(lq, lr, ln, ld)
             && bigint_divide_truncate(hq, hr, hn, hd);
        if (!ok)
            break;
        if (bigint_sign(lr) == 0) {
            done = true;
        } else if (bigint_compare(lq, hq) < 0) {
            bigint_set_int(hq, 1);
            ok = bigint_add(lq, lq, hq);
            done = true;
        } else {
            /* Continue with [1 / (hi - lq), 1 / (lo - lq)]. */
            bigint *old_ln = ln, *old_hn = hn;
            ln = hd;
            hd = lr;
            hn = ld;
            ld = hr;
            lr = old_ln;
            hr = old_hn;
        }
        /* The term is lq; p0 and q0 become scratch space. */
        ok = ok && bigint_mul(hq, lq, p1) && bigint_add(p0, p0, hq)
             && bigint_mul(hq, lq, q1) && bigint_add(q0, q0, hq);
        bigint *t = p0;
        p0 = p1;
        p1 = t;
        t = q0;
        q0 = q1;
        q1 = t;
    }
    bigint *n = bigint_new(), *d = bigint_new();
    ok = ok && n != NULL && d != NULL && bigint_copy(n, p1)
         && bigint_copy(d, q1) && (!negative || bigint_neg(n, n));
    scheme__free_bigints(b, 12);
    if (!ok) {
        bigint_free(n);
        bigint_free(d);
        return SCHEME_ERROR_OUT_OF_MEMORY;
    }
    return status_of(scheme__make_rational_from_bigints(gc, n, d, out));
}

static scheme_status rationalize_impl(scheme_gc *gc, scheme_value x,
                                      scheme_value y, scheme_value *out)
{
    if (!scheme_is_real(x) || !scheme_is_real(y))
        return SCHEME_ERROR_WRONG_TYPE;
    bool inexact = scheme_is_flonum(x) || scheme_is_flonum(y);
    if (inexact) {
        double dx, dy;
        if (!scheme_real_to_double(x, &dx) || !scheme_real_to_double(y, &dy))
            return SCHEME_ERROR_OUT_OF_MEMORY;
        if (isnan(dx) || isnan(dy))
            return make_flonum(gc, NAN, out);
        if (isinf(dy))
            return make_flonum(gc, isinf(dx) ? NAN : 0.0, out);
        if (isinf(dx))
            return make_flonum(gc, dx, out);
    }

    scheme_value t[3] = { x, y, fixnum(0) };
    SCHEME_GC_PROTECT_ARRAY(gc, t);
    scheme_status s = scheme_exact(gc, x, &t[0]);
    if (s == SCHEME_OK)
        s = scheme_exact(gc, y, &t[1]);
    if (s == SCHEME_OK)
        s = abs_impl(gc, t[1], &t[1]);
    if (s == SCHEME_OK)
        s = exact_arith(gc, OP_SUB, t[0], t[1], &t[2]);
    if (s == SCHEME_OK)
        s = exact_arith(gc, OP_ADD, t[0], t[1], &t[1]);
    if (s == SCHEME_OK)
        s = simplest_rational(gc, t[2], t[1], &t[0]);
    if (s == SCHEME_OK) {
        if (inexact)
            s = scheme_inexact(gc, t[0], out);
        else
            *out = t[0];
    }
    SCHEME_GC_UNPROTECT(gc, t);
    return s;
}

scheme_status scheme_rationalize(scheme_gc *gc, scheme_value x,
                                 scheme_value y, scheme_value *out)
{
    return run_binary(gc, rationalize_impl, x, y, out);
}

static bool is_fixnum_value(scheme_value v, intptr_t n)
{
    return scheme_is_eq(v, fixnum(n));
}

static scheme_status elementary(scheme_gc *gc, elementary_fn fn,
                                scheme_value z, scheme_value *out)
{
    if (!scheme_is_number(z))
        return SCHEME_ERROR_WRONG_TYPE;

    /* Exact arguments with exact results. */
    if (is_exact_zero(z) && fn != FN_LOG && fn != FN_ACOS) {
        *out = fixnum(fn == FN_EXP || fn == FN_COS ? 1 : 0);
        return SCHEME_OK;
    }
    if (is_fixnum_value(z, 1) && (fn == FN_LOG || fn == FN_ACOS)) {
        *out = fixnum(0);
        return SCHEME_OK;
    }

    if (!scheme_is_compnum(z)) {
        double x;
        if (!scheme_real_to_double(z, &x))
            return SCHEME_ERROR_OUT_OF_MEMORY;
        /* Arguments outside the real domain continue as complex. */
        if (fn == FN_LOG && x < 0.0)
            return make_inexact_complex(gc, clog(CMPLX(x, 0.0)), out);
        if ((fn == FN_ASIN || fn == FN_ACOS) && fabs(x) > 1.0) {
            /* The sign of the zero selects the side of the branch cut. */
            double complex c = CMPLX(x, x > 0.0 ? -0.0 : 0.0);
            c = fn == FN_ASIN ? casin(c) : cacos(c);
            return make_inexact_complex(gc, c, out);
        }
        double r = 0.0;
        switch (fn) {
        case FN_EXP:
            r = exp(x);
            break;
        case FN_LOG:
            r = log(x);
            break;
        case FN_SIN:
            r = sin(x);
            break;
        case FN_COS:
            r = cos(x);
            break;
        case FN_TAN:
            r = tan(x);
            break;
        case FN_ASIN:
            r = asin(x);
            break;
        case FN_ACOS:
            r = acos(x);
            break;
        case FN_ATAN:
            r = atan(x);
            break;
        }
        return make_flonum(gc, r, out);
    }

    double complex c;
    if (!to_complex(z, &c))
        return SCHEME_ERROR_OUT_OF_MEMORY;
    switch (fn) {
    case FN_EXP:
        c = cexp(c);
        break;
    case FN_LOG:
        c = clog(c);
        break;
    case FN_SIN:
        c = csin(c);
        break;
    case FN_COS:
        c = ccos(c);
        break;
    case FN_TAN:
        c = ctan(c);
        break;
    case FN_ASIN:
        c = casin(c);
        break;
    case FN_ACOS:
        c = cacos(c);
        break;
    case FN_ATAN:
        c = catan(c);
        break;
    }
    return make_inexact_complex(gc, c, out);
}

#define ELEMENTARY(name, fn)                                               \
    static scheme_status name##_impl(scheme_gc *gc, scheme_value z,        \
                                     scheme_value *out)                    \
    {                                                                      \
        return elementary(gc, fn, z, out);                                 \
    }                                                                      \
                                                                           \
    scheme_status scheme_##name(scheme_gc *gc, scheme_value z,             \
                                scheme_value *out)                         \
    {                                                                      \
        return run_unary(gc, name##_impl, z, out);                         \
    }

ELEMENTARY(exp, FN_EXP)
ELEMENTARY(log, FN_LOG)
ELEMENTARY(sin, FN_SIN)
ELEMENTARY(cos, FN_COS)
ELEMENTARY(tan, FN_TAN)
ELEMENTARY(asin, FN_ASIN)
ELEMENTARY(acos, FN_ACOS)
ELEMENTARY(atan, FN_ATAN)

static scheme_status log_base_impl(scheme_gc *gc, scheme_value z,
                                   scheme_value base, scheme_value *out)
{
    if (!scheme_is_number(z) || !scheme_is_number(base))
        return SCHEME_ERROR_WRONG_TYPE;
    if (scheme_is_real(z) && scheme_is_real(base)) {
        double x, b;
        if (!scheme_real_to_double(z, &x)
            || !scheme_real_to_double(base, &b))
            return SCHEME_ERROR_OUT_OF_MEMORY;
        /* Dedicated functions are exact for powers of their base. */
        if (x >= 0.0 && b == 2.0)
            return make_flonum(gc, log2(x), out);
        if (x >= 0.0 && b == 10.0)
            return make_flonum(gc, log10(x), out);
    }
    scheme_value t[2] = { fixnum(0), fixnum(0) };
    SCHEME_GC_PROTECT_ARRAY(gc, t);
    scheme_status s = elementary(gc, FN_LOG, z, &t[0]);
    if (s == SCHEME_OK)
        s = elementary(gc, FN_LOG, base, &t[1]);
    if (s == SCHEME_OK)
        s = arith(gc, OP_DIV, t[0], t[1], out);
    SCHEME_GC_UNPROTECT(gc, t);
    return s;
}

scheme_status scheme_log_base(scheme_gc *gc, scheme_value z,
                              scheme_value base, scheme_value *out)
{
    return run_binary(gc, log_base_impl, z, base, out);
}

static scheme_status atan2_impl(scheme_gc *gc, scheme_value y,
                                scheme_value x, scheme_value *out)
{
    if (!scheme_is_real(y) || !scheme_is_real(x))
        return SCHEME_ERROR_WRONG_TYPE;
    double dy, dx;
    if (!scheme_real_to_double(y, &dy) || !scheme_real_to_double(x, &dx))
        return SCHEME_ERROR_OUT_OF_MEMORY;
    return make_flonum(gc, atan2(dy, dx), out);
}

scheme_status scheme_atan2(scheme_gc *gc, scheme_value y, scheme_value x,
                           scheme_value *out)
{
    return run_binary(gc, atan2_impl, y, x, out);
}

/* Sets root to the square root of a, and *exact to whether it is exact. */
static bool integer_root(const bigint *a, bigint *root, bigint *scratch,
                         bool *exact)
{
    if (!bigint_sqrt(root, a) || !bigint_mul(scratch, root, root))
        return false;
    *exact = bigint_compare(scratch, a) == 0;
    return true;
}

/*
 * Computes sqrt(n/d) for n, d > 0 as a correctly rounded double, from an
 * integer root of about 64 bits. If that root is inexact, adding half a
 * unit keeps it between the same neighbors and settles ties.
 */
static bool sqrt_ratio_to_double(const bigint *n, const bigint *d,
                                 double *out)
{
    long shift = 128 - ((long)bigint_bit_length(n)
                        - (long)bigint_bit_length(d));
    if (shift % 2 != 0)
        shift++;
    bigint *b[5];
    if (!scheme__new_bigints(b, 5))
        return false;
    bigint *num = b[0], *den = b[1], *m = b[2], *rem = b[3], *root = b[4];
    bool ok = shift >= 0
                  ? bigint_shift_left(num, n, (size_t)shift)
                        && bigint_copy(den, d)
                  : bigint_copy(num, n)
                        && bigint_shift_left(den, d, (size_t)-shift);
    bool exact = false;
    ok = ok && bigint_divide_truncate(m, rem, num, den)
         && integer_root(m, root, num, &exact);
    long half = shift / 2;
    if (ok && (!exact || bigint_sign(rem) != 0)) {
        bigint_set_int(num, 1);
        ok = bigint_shift_left(root, root, 1) && bigint_add(root, root, num);
        half++;
    }
    /* The result is root / 2^half. */
    if (ok && half >= 0) {
        bigint_set_int(den, 1);
        ok = bigint_shift_left(den, den, (size_t)half)
             && scheme__ratio_to_double(root, den, out);
    } else if (ok) {
        bigint_set_int(den, 1);
        ok = bigint_shift_left(root, root, (size_t)-half)
             && scheme__ratio_to_double(root, den, out);
    }
    scheme__free_bigints(b, 5);
    return ok;
}

/* The square root of a non-negative exact rational. */
static scheme_status exact_sqrt(scheme_gc *gc, scheme_value x,
                                scheme_value *out)
{
    bigint *b[5];
    if (!scheme__new_bigints(b, 5))
        return SCHEME_ERROR_OUT_OF_MEMORY;
    bigint *n = b[0], *d = b[1], *rn = b[2], *rd = b[3];
    bool exact_n = false, exact_d = false;
    bool ok = to_ratio(x, n, d) && bigint_abs(n, n)
              && integer_root(n, rn, b[4], &exact_n)
              && integer_root(d, rd, b[4], &exact_d);
    if (ok && exact_n && exact_d) {
        b[2] = b[3] = NULL;
        scheme__free_bigints(b, 5);
        return status_of(scheme__make_rational_from_bigints(gc, rn, rd, out));
    }
    double r = 0.0;
    ok = ok && sqrt_ratio_to_double(n, d, &r);
    scheme__free_bigints(b, 5);
    if (!ok)
        return SCHEME_ERROR_OUT_OF_MEMORY;
    return make_flonum(gc, r, out);
}

static scheme_status sqrt_impl(scheme_gc *gc, scheme_value z,
                               scheme_value *out)
{
    if (!scheme_is_number(z))
        return SCHEME_ERROR_WRONG_TYPE;
    if (scheme_is_compnum(z)) {
        double complex c;
        if (!to_complex(z, &c))
            return SCHEME_ERROR_OUT_OF_MEMORY;
        c = csqrt(c);
        /* On the branch cut, the root with the nonnegative imaginary part. */
        if (creal(c) == 0.0)
            c = CMPLX(0.0, fabs(cimag(c)));
        return make_inexact_complex(gc, c, out);
    }

    scheme_value root = fixnum(0);
    SCHEME_GC_PROTECT(gc, root);
    bool negative;
    scheme_status s;
    if (scheme_is_flonum(z)) {
        double x = scheme_flonum_value(z);
        negative = x < 0.0;
        s = make_flonum(gc, negative ? sqrt(-x) : sqrt(x), &root);
    } else {
        negative = exact_sign(z) < 0;
        s = exact_sqrt(gc, z, &root);
    }
    if (s == SCHEME_OK) {
        if (negative)
            s = status_of(scheme_make_rectangular(gc, fixnum(0), root, out));
        else
            *out = root;
    }
    SCHEME_GC_UNPROTECT(gc, root);
    return s;
}

scheme_status scheme_sqrt(scheme_gc *gc, scheme_value z, scheme_value *out)
{
    return run_unary(gc, sqrt_impl, z, out);
}

static scheme_status exact_integer_sqrt_impl(scheme_gc *gc, scheme_value k,
                                             scheme_value unused,
                                             scheme_value out[2])
{
    (void)unused;
    if (!scheme_is_exact_integer(k))
        return SCHEME_ERROR_WRONG_TYPE;
    if (exact_sign(k) < 0)
        return SCHEME_ERROR_OUT_OF_RANGE;
    bigint *b[3];
    if (!scheme__new_bigints(b, 3))
        return SCHEME_ERROR_OUT_OF_MEMORY;
    bigint *n = b[0], *root = b[1], *rest = b[2];
    bool ok = scheme__to_bigint(k, n) && bigint_sqrt(root, n)
              && bigint_mul(rest, root, root) && bigint_sub(rest, n, rest);
    b[1] = b[2] = NULL;
    scheme__free_bigints(b, 3);
    if (!ok) {
        bigint_free(root);
        bigint_free(rest);
        return SCHEME_ERROR_OUT_OF_MEMORY;
    }
    scheme_value t[2] = { fixnum(0), fixnum(0) };
    SCHEME_GC_PROTECT_ARRAY(gc, t);
    ok = scheme_make_integer_from_bigint(gc, root, &t[0]);
    if (ok)
        ok = scheme_make_integer_from_bigint(gc, rest, &t[1]);
    else
        bigint_free(rest);
    if (ok) {
        out[0] = t[0];
        out[1] = t[1];
    }
    SCHEME_GC_UNPROTECT(gc, t);
    return status_of(ok);
}

scheme_status scheme_exact_integer_sqrt(scheme_gc *gc, scheme_value k,
                                        scheme_value *root,
                                        scheme_value *rest)
{
    return run_pair(gc, exact_integer_sqrt_impl, k, fixnum(0), root, rest);
}

/* a^b for an exact base a and a non-zero exact integer exponent b. */
static scheme_status exact_power(scheme_gc *gc, scheme_value a,
                                 scheme_value b, scheme_value *out)
{
    bool negative = exact_sign(b) < 0;
    if (is_exact_zero(a)) {
        if (negative)
            return SCHEME_ERROR_DIVISION_BY_ZERO;
        *out = fixnum(0);
        return SCHEME_OK;
    }
    if (is_fixnum_value(a, 1) || is_fixnum_value(a, -1)) {
        *out = is_fixnum_value(a, -1) && scheme_is_odd(b) ? a : fixnum(1);
        return SCHEME_OK;
    }
    if (!scheme_is_fixnum(b))
        return SCHEME_ERROR_RESTRICTION;
    uintmax_t e = magnitude_of(scheme_fixnum_value(b));

    if (!scheme_is_compnum(a)) {
        if (e > INT_MAX)
            return SCHEME_ERROR_RESTRICTION;
        bigint *t[2];
        if (!scheme__new_bigints(t, 2))
            return SCHEME_ERROR_OUT_OF_MEMORY;
        bigint *n = t[0], *d = t[1];
        if (negative) {
            n = t[1];
            d = t[0];
        }
        /* Powers of coprime numbers stay coprime. */
        if (!to_ratio(a, t[0], t[1]) || !bigint_pow(t[0], t[0], (int)e)
            || !bigint_pow(t[1], t[1], (int)e) || !scheme__reduce(n, d)) {
            scheme__free_bigints(t, 2);
            return SCHEME_ERROR_OUT_OF_MEMORY;
        }
        return status_of(scheme__make_rational_from_bigints(gc, n, d, out));
    }

    /* Square and multiply; t[0] is the result, t[1] the current square. */
    scheme_value t[2] = { fixnum(1), a };
    SCHEME_GC_PROTECT_ARRAY(gc, t);
    scheme_status s = SCHEME_OK;
    while (s == SCHEME_OK && e > 0) {
        if (e & 1)
            s = arith(gc, OP_MUL, t[0], t[1], &t[0]);
        e >>= 1;
        if (s == SCHEME_OK && e > 0)
            s = arith(gc, OP_MUL, t[1], t[1], &t[1]);
    }
    if (s == SCHEME_OK) {
        if (negative)
            s = arith(gc, OP_DIV, fixnum(1), t[0], out);
        else
            *out = t[0];
    }
    SCHEME_GC_UNPROTECT(gc, t);
    return s;
}

static scheme_status expt_impl(scheme_gc *gc, scheme_value a,
                               scheme_value b, scheme_value *out)
{
    if (!scheme_is_number(a) || !scheme_is_number(b))
        return SCHEME_ERROR_WRONG_TYPE;
    if (is_exact_zero(b)) {
        if (!scheme_is_exact(a))
            return make_flonum(gc, 1.0, out);
        *out = fixnum(1);
        return SCHEME_OK;
    }
    if (scheme_is_exact(a) && scheme_is_exact_integer(b))
        return exact_power(gc, a, b, out);

    if (scheme_is_zero(a)) {
        scheme_value re = scheme_real_part(b);
        if (scheme_is_flonum(re) && isnan(scheme_flonum_value(re)))
            return make_flonum(gc, NAN, out);
        if (scheme_is_positive(re)) {
            if (scheme_is_exact(a) && scheme_is_exact(b)) {
                *out = fixnum(0);
                return SCHEME_OK;
            }
            return make_flonum(gc, 0.0, out);
        }
        if (scheme_is_exact(a))
            return SCHEME_ERROR_DIVISION_BY_ZERO;
    }

    if (!scheme_is_compnum(a) && !scheme_is_compnum(b)) {
        double x, y;
        if (!scheme_real_to_double(a, &x) || !scheme_real_to_double(b, &y))
            return SCHEME_ERROR_OUT_OF_MEMORY;
        /* Negative bases with fractional exponents have complex powers. */
        if (x >= 0.0 || isnan(x) || floor(y) == y || isinf(y))
            return make_flonum(gc, pow(x, y), out);
        return make_inexact_complex(gc, cpow(CMPLX(x, 0.0), CMPLX(y, 0.0)),
                                    out);
    }
    double complex x, y;
    if (!to_complex(a, &x) || !to_complex(b, &y))
        return SCHEME_ERROR_OUT_OF_MEMORY;
    return make_inexact_complex(gc, cpow(x, y), out);
}

scheme_status scheme_expt(scheme_gc *gc, scheme_value z1, scheme_value z2,
                          scheme_value *out)
{
    return run_binary(gc, expt_impl, z1, z2, out);
}

static scheme_status make_polar_impl(scheme_gc *gc, scheme_value magnitude,
                                     scheme_value angle, scheme_value *out)
{
    if (!scheme_is_real(magnitude) || !scheme_is_real(angle))
        return SCHEME_ERROR_WRONG_TYPE;
    if (is_exact_zero(angle)) {
        *out = magnitude;
        return SCHEME_OK;
    }
    double m, a;
    if (!scheme_real_to_double(magnitude, &m)
        || !scheme_real_to_double(angle, &a))
        return SCHEME_ERROR_OUT_OF_MEMORY;
    return make_inexact_complex(gc, CMPLX(m * cos(a), m * sin(a)), out);
}

scheme_status scheme_make_polar(scheme_gc *gc, scheme_value magnitude,
                                scheme_value angle, scheme_value *out)
{
    return run_binary(gc, make_polar_impl, magnitude, angle, out);
}

scheme_value scheme_real_part(scheme_value z)
{
    assert(scheme_is_number(z));
    return scheme_is_compnum(z) ? scheme_compnum_real(z) : z;
}

scheme_value scheme_imag_part(scheme_value z)
{
    assert(scheme_is_number(z));
    return scheme_is_compnum(z) ? scheme_compnum_imag(z) : fixnum(0);
}

static scheme_status magnitude_impl(scheme_gc *gc, scheme_value z,
                                    scheme_value *out)
{
    if (!scheme_is_number(z))
        return SCHEME_ERROR_WRONG_TYPE;
    if (!scheme_is_compnum(z))
        return abs_impl(gc, z, out);
    scheme_value re = scheme_compnum_real(z), im = scheme_compnum_imag(z);
    if (!scheme_is_exact(z)) {
        return make_flonum(gc, hypot(scheme_flonum_value(re),
                                     scheme_flonum_value(im)),
                           out);
    }
    scheme_value sum = fixnum(0);
    SCHEME_GC_PROTECT(gc, sum);
    scheme_status s = multiply_both(gc, OP_ADD, re, re, im, im, &sum);
    if (s == SCHEME_OK)
        s = sqrt_impl(gc, sum, out);
    SCHEME_GC_UNPROTECT(gc, sum);
    return s;
}

scheme_status scheme_magnitude(scheme_gc *gc, scheme_value z,
                               scheme_value *out)
{
    return run_unary(gc, magnitude_impl, z, out);
}

static scheme_status angle_impl(scheme_gc *gc, scheme_value z,
                                scheme_value *out)
{
    if (!scheme_is_number(z))
        return SCHEME_ERROR_WRONG_TYPE;
    if (scheme_is_exact_rational(z) && exact_sign(z) >= 0) {
        *out = fixnum(0);
        return SCHEME_OK;
    }
    double complex c;
    if (!to_complex(z, &c))
        return SCHEME_ERROR_OUT_OF_MEMORY;
    return make_flonum(gc, carg(c), out);
}

scheme_status scheme_angle(scheme_gc *gc, scheme_value z, scheme_value *out)
{
    return run_unary(gc, angle_impl, z, out);
}
