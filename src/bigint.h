/*
 * Arbitrary-precision integers.
 *
 * Functions that return bool report false if memory is exhausted or the
 * result would exceed the limit of bigint_set_max_bits(); the result operand
 * then holds an unspecified but valid value. A result operand may be the
 * same object as an argument.
 */

#ifndef BIGINT_H
#define BIGINT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct bigint bigint;

/**
 * Limits the results of arithmetic on the calling thread to bits bits; an
 * operation whose result could be larger fails. SIZE_MAX means no limit,
 * the default.
 *
 * @return the previous limit.
 */
size_t bigint_set_max_bits(size_t bits);

/**
 * Whether an operation on the calling thread failed for the limit since
 * the last call, rather than for memory.
 */
bool bigint_exceeded(void);

/** Creates a bigint with the value 0. @return NULL if memory is exhausted. */
bigint *bigint_new(void);

/** Accepts NULL. */
void bigint_free(bigint *a);

/** Bytes of memory the bigint occupies. */
size_t bigint_memory_size(const bigint *a);

bool bigint_copy(bigint *r, const bigint *a);

void bigint_set_int(bigint *r, intmax_t n);
bool bigint_is_int(const bigint *a);

/** a must satisfy bigint_is_int(). */
intmax_t bigint_get_int(const bigint *a);

/** @return -1, 0 or 1. */
int bigint_sign(const bigint *a);

/** @return -1, 0 or 1 as a is less than, equal to or greater than b. */
int bigint_compare(const bigint *a, const bigint *b);

bool bigint_is_even(const bigint *a);

/**
 * Word k of the magnitude, the least significant first, for hashing.
 *
 * @return false past the last word.
 */
bool bigint_word(const bigint *a, size_t k, uint64_t *out);

/** Number of bits in the magnitude; 0 for zero. */
size_t bigint_bit_length(const bigint *a);

bool bigint_add(bigint *r, const bigint *a, const bigint *b);
bool bigint_sub(bigint *r, const bigint *a, const bigint *b);
bool bigint_mul(bigint *r, const bigint *a, const bigint *b);
bool bigint_neg(bigint *r, const bigint *a);
bool bigint_abs(bigint *r, const bigint *a);

/**
 * Divides a by b, which must not be zero, rounding the quotient toward
 * zero. The remainder has the sign of a. Either q or rem may be NULL; they
 * must not be the same object.
 */
bool bigint_divide_truncate(bigint *q, bigint *rem, const bigint *a,
                            const bigint *b);

/** Multiplies a by 2 to the power of bits, which must be at most INT_MAX. */
bool bigint_shift_left(bigint *r, const bigint *a, size_t bits);

/** The greatest common divisor, which is never negative. */
bool bigint_gcd(bigint *r, const bigint *a, const bigint *b);

/** exponent must not be negative. */
bool bigint_pow(bigint *r, const bigint *a, int exponent);

/** The largest integer whose square is at most a; a must not be negative. */
bool bigint_sqrt(bigint *r, const bigint *a);

/**
 * Parses len bytes: an optional sign followed by at least one digit valid
 * in radix, which must be between 2 and 36. Letters may be in either case.
 */
bool bigint_from_ascii(bigint *r, const char *s, size_t len, int radix);

/** Length of bigint_to_ascii() output, without the terminating NUL. */
bool bigint_ascii_length(const bigint *a, int radix, size_t *len);

/**
 * Writes a in radix, between 2 and 36, with lowercase letters and a leading
 * '-' if negative, followed by a NUL. dst must hold bigint_ascii_length()
 * plus one bytes.
 */
bool bigint_to_ascii(const bigint *a, int radix, char *dst);

#endif
