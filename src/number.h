/*
 * Scheme numbers on the heap and their normal forms.
 *
 * Every number has exactly one representation:
 *   - an exact integer is a fixnum if it fits, otherwise a bignum;
 *   - an exact non-integer is a ratnum in lowest terms with a denominator
 *     greater than one;
 *   - an inexact real is a flonum;
 *   - a non-real is a compnum whose parts are both exact or both inexact,
 *     and whose imaginary part is not an exact zero.
 * Numbers are immutable.
 */

#ifndef SCHEME_NUMBER_H
#define SCHEME_NUMBER_H

#include "bigint.h"
#include "gc.h"

#include <stdint.h>

typedef struct {
  scheme__object header;
  bigint *value;
} scheme__bignum;

typedef struct {
  scheme__object header;
  scheme_value numerator;
  scheme_value denominator;
} scheme__ratnum;

typedef struct {
  scheme__object header;
  double value;
} scheme__flonum;

typedef struct {
  scheme__object header;
  scheme_value real;
  scheme_value imag;
} scheme__compnum;

/**
 * SCHEME_OK, or why making a number failed: SCHEME_ERROR_RESTRICTION for the
 * size limit of bigint_set_max_bits(), else SCHEME_ERROR_OUT_OF_MEMORY.
 */
static inline scheme_status scheme__number_status(bool ok) {
  if (ok)
    return SCHEME_OK;
  return bigint_exceeded() ? SCHEME_ERROR_RESTRICTION
                           : SCHEME_ERROR_OUT_OF_MEMORY;
}

static inline bool scheme__is_object_type(scheme_value v, scheme_type type) {
  return scheme__is_object(v) && scheme__object_of(v)->type == type;
}

static inline bool scheme_is_bignum(scheme_value v) {
  return scheme__is_object_type(v, SCHEME_TYPE_BIGNUM);
}

static inline bool scheme_is_ratnum(scheme_value v) {
  return scheme__is_object_type(v, SCHEME_TYPE_RATNUM);
}

static inline bool scheme_is_flonum(scheme_value v) {
  return scheme__is_immediate_flonum(v) ||
         scheme__is_object_type(v, SCHEME_TYPE_FLONUM);
}

static inline bool scheme_is_compnum(scheme_value v) {
  return scheme__is_object_type(v, SCHEME_TYPE_COMPNUM);
}

static inline bool scheme_is_exact_integer(scheme_value v) {
  return scheme_is_fixnum(v) || scheme_is_bignum(v);
}

static inline bool scheme_is_exact_rational(scheme_value v) {
  return scheme_is_exact_integer(v) || scheme_is_ratnum(v);
}

static inline bool scheme_is_real(scheme_value v) {
  return scheme_is_exact_rational(v) || scheme_is_flonum(v);
}

static inline bool scheme_is_number(scheme_value v) {
  return scheme_is_real(v) || scheme_is_compnum(v);
}

/** v must be a number. */
static inline bool scheme_is_exact(scheme_value v) {
  assert(scheme_is_number(v));
  if (scheme_is_compnum(v))
    v = ((const scheme__compnum *)scheme__object_of(v))->real;
  return !scheme_is_flonum(v);
}

/**
 * Returns the exact integer n.
 *
 * @return false if memory is exhausted; *out is then unchanged.
 */
bool scheme_make_integer(scheme_gc *gc, intmax_t n, scheme_value *out);

/**
 * Returns the exact integer with the value of b and frees b, also when it
 * fails.
 *
 * @return false if memory is exhausted; *out is then unchanged.
 */
bool scheme_make_integer_from_bigint(scheme_gc *gc, bigint *b,
                                     scheme_value *out);

/**
 * Returns numerator/denominator in normal form. Both must be exact
 * integers, and the denominator must not be zero.
 *
 * @return false if memory is exhausted; *out is then unchanged.
 */
bool scheme_make_rational(scheme_gc *gc, scheme_value numerator,
                          scheme_value denominator, scheme_value *out);

/** Allocates d as a heap object, for doubles without an immediate form. */
bool scheme__make_heap_flonum(scheme_gc *gc, double d, scheme_value *out);

/** @return false if memory is exhausted; *out is then unchanged. */
static inline bool scheme_make_flonum(scheme_gc *gc, double d,
                                      scheme_value *out) {
  return scheme__encode_flonum(d, out) || scheme__make_heap_flonum(gc, d, out);
}

/**
 * Returns real+imag*i in normal form. Both must be real. If one of them is
 * inexact, the other is converted to inexact.
 *
 * @return false if memory is exhausted; *out is then unchanged.
 */
bool scheme_make_rectangular(scheme_gc *gc, scheme_value real,
                             scheme_value imag, scheme_value *out);

/**
 * Converts a real number to the nearest double, rounding half to even.
 *
 * @return false if memory is exhausted.
 */
bool scheme_real_to_double(scheme_value v, double *out);

/**
 * Returns the inexact number nearest to z. On failure *out is unchanged.
 */
scheme_status scheme_inexact(scheme_gc *gc, scheme_value z, scheme_value *out);

/**
 * Returns the exact number with the same value as z. Infinities and NaNs
 * are out of range. On failure *out is unchanged.
 */
scheme_status scheme_exact(scheme_gc *gc, scheme_value z, scheme_value *out);

/* Building blocks for the arithmetic. */

/** Allocates count bigints, or none if memory is exhausted. */
bool scheme__new_bigints(bigint **b, size_t count);

/** Frees count bigints, some of which may be NULL. */
void scheme__free_bigints(bigint **b, size_t count);

/** Copies an exact integer into b. */
bool scheme__to_bigint(scheme_value v, bigint *b);

/** Reduces n/d to lowest terms with d > 0. */
bool scheme__reduce(bigint *n, bigint *d);

/** Builds the number n/d from reduced bigints and frees both. */
bool scheme__make_rational_from_bigints(scheme_gc *gc, bigint *n, bigint *d,
                                        scheme_value *out);

/** Computes n/d, for n >= 0 and d > 0, as a correctly rounded double. */
bool scheme__ratio_to_double(const bigint *n, const bigint *d, double *out);

/** Converts a finite double to the exact number with the same value. */
bool scheme__double_to_exact(scheme_gc *gc, double x, scheme_value *out);

/** The value of a bignum, which must not be modified. */
static inline const bigint *scheme_bignum_value(scheme_value v) {
  assert(scheme_is_bignum(v));
  return ((const scheme__bignum *)scheme__object_of(v))->value;
}

static inline scheme_value scheme_ratnum_numerator(scheme_value v) {
  assert(scheme_is_ratnum(v));
  return ((const scheme__ratnum *)scheme__object_of(v))->numerator;
}

static inline scheme_value scheme_ratnum_denominator(scheme_value v) {
  assert(scheme_is_ratnum(v));
  return ((const scheme__ratnum *)scheme__object_of(v))->denominator;
}

static inline double scheme_flonum_value(scheme_value v) {
  assert(scheme_is_flonum(v));
  if (scheme__is_immediate_flonum(v))
    return scheme__decode_flonum(v);
  return ((const scheme__flonum *)scheme__object_of(v))->value;
}

static inline scheme_value scheme_compnum_real(scheme_value v) {
  assert(scheme_is_compnum(v));
  return ((const scheme__compnum *)scheme__object_of(v))->real;
}

static inline scheme_value scheme_compnum_imag(scheme_value v) {
  assert(scheme_is_compnum(v));
  return ((const scheme__compnum *)scheme__object_of(v))->imag;
}

#endif
