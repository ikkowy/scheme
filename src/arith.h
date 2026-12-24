/*
 * Arithmetic on Scheme numbers.
 *
 * Operations that can fail return a scheme_status and leave their outputs
 * unchanged on failure. Arguments of the wrong type yield
 * SCHEME_ERROR_WRONG_TYPE. An inexact argument makes the result inexact,
 * even when the other argument is an exact zero. Exact and inexact numbers
 * are compared by their exact values.
 */

#ifndef SCHEME_ARITH_H
#define SCHEME_ARITH_H

#include "number.h"

typedef enum {
    SCHEME_ORDER_LESS = -1,
    SCHEME_ORDER_EQUAL = 0,
    SCHEME_ORDER_GREATER = 1,
    /* At least one of the numbers is a NaN. */
    SCHEME_ORDER_UNORDERED = 2
} scheme_order;

/** Whether v is a number with an integer value, such as 2 or 2.0. */
bool scheme_is_integer(scheme_value v);

/** Whether v is an exact rational or a finite flonum. */
bool scheme_is_rational(scheme_value v);

/** z must be a number. */
bool scheme_is_nan(scheme_value z);

/** z must be a number. */
bool scheme_is_infinite(scheme_value z);

/** z must be a number. */
bool scheme_is_finite(scheme_value z);

/** z must be a number. */
bool scheme_is_zero(scheme_value z);

/** x must be real. A NaN is neither positive nor negative. */
bool scheme_is_positive(scheme_value x);

/** x must be real. */
bool scheme_is_negative(scheme_value x);

/** n must satisfy scheme_is_integer(). */
bool scheme_is_odd(scheme_value n);

/** n must satisfy scheme_is_integer(). */
bool scheme_is_even(scheme_value n);

/** Compares two reals. */
scheme_status scheme_compare(scheme_gc *gc, scheme_value x, scheme_value y,
                             scheme_order *out);

/** Whether two numbers are numerically equal. */
scheme_status scheme_number_equal(scheme_gc *gc, scheme_value z1,
                                  scheme_value z2, bool *out);

scheme_status scheme_add(scheme_gc *gc, scheme_value z1, scheme_value z2,
                         scheme_value *out);

scheme_status scheme_subtract(scheme_gc *gc, scheme_value z1, scheme_value z2,
                              scheme_value *out);

scheme_status scheme_multiply(scheme_gc *gc, scheme_value z1, scheme_value z2,
                              scheme_value *out);

/** Dividing by an exact zero yields SCHEME_ERROR_DIVISION_BY_ZERO. */
scheme_status scheme_divide(scheme_gc *gc, scheme_value z1, scheme_value z2,
                            scheme_value *out);

scheme_status scheme_negate(scheme_gc *gc, scheme_value z, scheme_value *out);

scheme_status scheme_square(scheme_gc *gc, scheme_value z, scheme_value *out);

scheme_status scheme_abs(scheme_gc *gc, scheme_value x, scheme_value *out);

/** The larger of two reals; inexact if either of them is. */
scheme_status scheme_max(scheme_gc *gc, scheme_value x, scheme_value y,
                         scheme_value *out);

/** The smaller of two reals; inexact if either of them is. */
scheme_status scheme_min(scheme_gc *gc, scheme_value x, scheme_value y,
                         scheme_value *out);

/**
 * Divides integers, rounding the quotient toward negative infinity. Either
 * output may be NULL.
 */
scheme_status scheme_floor_divide(scheme_gc *gc, scheme_value n1,
                                  scheme_value n2, scheme_value *quotient,
                                  scheme_value *remainder);

/**
 * Divides integers, rounding the quotient toward zero. Either output may
 * be NULL.
 */
scheme_status scheme_truncate_divide(scheme_gc *gc, scheme_value n1,
                                     scheme_value n2, scheme_value *quotient,
                                     scheme_value *remainder);

/** The greatest common divisor of two integers, never negative. */
scheme_status scheme_gcd(scheme_gc *gc, scheme_value n1, scheme_value n2,
                         scheme_value *out);

/** The least common multiple of two integers, never negative. */
scheme_status scheme_lcm(scheme_gc *gc, scheme_value n1, scheme_value n2,
                         scheme_value *out);

/** The numerator of a rational in lowest terms. */
scheme_status scheme_numerator(scheme_gc *gc, scheme_value q,
                               scheme_value *out);

/** The positive denominator of a rational in lowest terms. */
scheme_status scheme_denominator(scheme_gc *gc, scheme_value q,
                                 scheme_value *out);

scheme_status scheme_floor(scheme_gc *gc, scheme_value x, scheme_value *out);

scheme_status scheme_ceiling(scheme_gc *gc, scheme_value x,
                             scheme_value *out);

scheme_status scheme_truncate(scheme_gc *gc, scheme_value x,
                              scheme_value *out);

/** Rounds to the nearest integer, and to even on a tie. */
scheme_status scheme_round(scheme_gc *gc, scheme_value x, scheme_value *out);

/** The simplest rational that differs from x by no more than y. */
scheme_status scheme_rationalize(scheme_gc *gc, scheme_value x,
                                 scheme_value y, scheme_value *out);

scheme_status scheme_exp(scheme_gc *gc, scheme_value z, scheme_value *out);

/** The natural logarithm, complex for negative reals. */
scheme_status scheme_log(scheme_gc *gc, scheme_value z, scheme_value *out);

/** The logarithm of z to the given base. */
scheme_status scheme_log_base(scheme_gc *gc, scheme_value z,
                              scheme_value base, scheme_value *out);

scheme_status scheme_sin(scheme_gc *gc, scheme_value z, scheme_value *out);

scheme_status scheme_cos(scheme_gc *gc, scheme_value z, scheme_value *out);

scheme_status scheme_tan(scheme_gc *gc, scheme_value z, scheme_value *out);

scheme_status scheme_asin(scheme_gc *gc, scheme_value z, scheme_value *out);

scheme_status scheme_acos(scheme_gc *gc, scheme_value z, scheme_value *out);

scheme_status scheme_atan(scheme_gc *gc, scheme_value z, scheme_value *out);

/** The angle of the point (x, y), for reals y and x. */
scheme_status scheme_atan2(scheme_gc *gc, scheme_value y, scheme_value x,
                           scheme_value *out);

/**
 * The principal square root. It is exact for exact squares of rationals,
 * including negative ones.
 */
scheme_status scheme_sqrt(scheme_gc *gc, scheme_value z, scheme_value *out);

/**
 * Splits a non-negative exact integer k into root*root + rest with the
 * largest possible root. Negative k is out of range.
 */
scheme_status scheme_exact_integer_sqrt(scheme_gc *gc, scheme_value k,
                                        scheme_value *root,
                                        scheme_value *rest);

/**
 * z1 raised to the power z2. An exact base and an exact integer exponent
 * give an exact result. Exponents too large to compute exactly, such as
 * bignums, yield SCHEME_ERROR_RESTRICTION.
 */
scheme_status scheme_expt(scheme_gc *gc, scheme_value z1, scheme_value z2,
                          scheme_value *out);

/** The number with the given magnitude and angle, both real. */
scheme_status scheme_make_polar(scheme_gc *gc, scheme_value magnitude,
                                scheme_value angle, scheme_value *out);

/** z must be a number. */
scheme_value scheme_real_part(scheme_value z);

/** z must be a number. The imaginary part of a real is an exact zero. */
scheme_value scheme_imag_part(scheme_value z);

scheme_status scheme_magnitude(scheme_gc *gc, scheme_value z,
                               scheme_value *out);

scheme_status scheme_angle(scheme_gc *gc, scheme_value z, scheme_value *out);

#endif
