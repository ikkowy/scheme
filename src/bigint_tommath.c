#include "bigint.h"

#include <assert.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <tommath.h>

_Static_assert(INTMAX_MAX == INT64_MAX, "intmax_t must have 64 bits");

struct bigint {
  mp_int n;
};

/* Per thread, as each instance runs on one thread at a time. */
static _Thread_local size_t max_bits = SIZE_MAX;

size_t bigint_set_max_bits(size_t bits) {
  size_t old = max_bits;
  max_bits = bits;
  return old;
}

static _Thread_local bool exceeded = false;

bool bigint_exceeded(void) {
  bool was = exceeded;
  exceeded = false;
  return was;
}

/* Whether a result of up to bits bits is allowed. */
static bool allows(size_t bits) {
  if (bits <= max_bits)
    return true;
  exceeded = true;
  return false;
}

static size_t bits_of(const bigint *a) { return (size_t)mp_count_bits(&a->n); }

static size_t larger(size_t a, size_t b) { return a > b ? a : b; }

/*
 * Finishes an operation whose result was allowed by a bound below its
 * size: the result itself must be allowed, too.
 */
static bool finish(mp_err e, const bigint *r) {
  return e == MP_OKAY && allows(bits_of(r));
}

bigint *bigint_new(void) {
  bigint *a = malloc(sizeof(*a));
  if (a == NULL)
    return NULL;
  if (mp_init(&a->n) != MP_OKAY) {
    free(a);
    return NULL;
  }
  return a;
}

void bigint_free(bigint *a) {
  if (a == NULL)
    return;
  mp_clear(&a->n);
  free(a);
}

size_t bigint_memory_size(const bigint *a) {
  return sizeof(*a) + (size_t)a->n.alloc * sizeof(mp_digit);
}

bool bigint_copy(bigint *r, const bigint *a) {
  return mp_copy(&a->n, &r->n) == MP_OKAY;
}

void bigint_set_int(bigint *r, intmax_t n) { mp_set_i64(&r->n, n); }

bool bigint_is_int(const bigint *a) {
  int bits = mp_count_bits(&a->n);
  if (bits < 64)
    return true;
  return bits == 64 && mp_isneg(&a->n) &&
         mp_get_mag_u64(&a->n) == (uint64_t)1 << 63;
}

intmax_t bigint_get_int(const bigint *a) {
  assert(bigint_is_int(a));
  uint64_t mag = mp_get_mag_u64(&a->n);
  if (!mp_isneg(&a->n))
    return (intmax_t)mag;
  return mag == (uint64_t)1 << 63 ? INTMAX_MIN : -(intmax_t)mag;
}

int bigint_sign(const bigint *a) {
  if (mp_iszero(&a->n))
    return 0;
  return mp_isneg(&a->n) ? -1 : 1;
}

bool bigint_word(const bigint *a, size_t k, uint64_t *out) {
  if (k >= (size_t)a->n.used)
    return false;
  *out = (uint64_t)a->n.dp[k];
  return true;
}

int bigint_compare(const bigint *a, const bigint *b) {
  switch (mp_cmp(&a->n, &b->n)) {
  case MP_LT:
    return -1;
  case MP_GT:
    return 1;
  default:
    return 0;
  }
}

bool bigint_is_even(const bigint *a) { return mp_iseven(&a->n); }

size_t bigint_bit_length(const bigint *a) { return bits_of(a); }

bool bigint_add(bigint *r, const bigint *a, const bigint *b) {
  if (!allows(larger(bits_of(a), bits_of(b))))
    return false;
  return finish(mp_add(&a->n, &b->n, &r->n), r);
}

bool bigint_sub(bigint *r, const bigint *a, const bigint *b) {
  if (!allows(larger(bits_of(a), bits_of(b))))
    return false;
  return finish(mp_sub(&a->n, &b->n, &r->n), r);
}

bool bigint_mul(bigint *r, const bigint *a, const bigint *b) {
  size_t bits = bits_of(a) + bits_of(b);
  if (bits > 0 && !allows(bits - 1))
    return false;
  return finish(mp_mul(&a->n, &b->n, &r->n), r);
}

bool bigint_neg(bigint *r, const bigint *a) {
  return mp_neg(&a->n, &r->n) == MP_OKAY;
}

bool bigint_abs(bigint *r, const bigint *a) {
  return mp_abs(&a->n, &r->n) == MP_OKAY;
}

bool bigint_divide_truncate(bigint *q, bigint *rem, const bigint *a,
                            const bigint *b) {
  assert(!mp_iszero(&b->n));
  assert(q == NULL || q != rem);
  return mp_div(&a->n, &b->n, q != NULL ? &q->n : NULL,
                rem != NULL ? &rem->n : NULL) == MP_OKAY;
}

bool bigint_shift_left(bigint *r, const bigint *a, size_t bits) {
  assert(bits <= INT_MAX);
  if (!allows(bits_of(a) + bits))
    return false;
  return mp_mul_2d(&a->n, (int)bits, &r->n) == MP_OKAY;
}

bool bigint_gcd(bigint *r, const bigint *a, const bigint *b) {
  return mp_gcd(&a->n, &b->n, &r->n) == MP_OKAY;
}

bool bigint_pow(bigint *r, const bigint *a, int exponent) {
  assert(exponent >= 0);
  /* The result takes at least (bits - 1) * exponent + 1 bits. */
  size_t bits = bits_of(a);
  if (exponent > 1 && bits > 1 &&
      (bits - 1 > (SIZE_MAX - 1) / (size_t)exponent ||
       !allows((bits - 1) * (size_t)exponent + 1)))
    return false;
  return finish(mp_expt_n(&a->n, exponent, &r->n), r);
}

bool bigint_sqrt(bigint *r, const bigint *a) {
  assert(!mp_isneg(&a->n));
  return mp_sqrt(&a->n, &r->n) == MP_OKAY;
}

bool bigint_from_ascii(bigint *r, const char *s, size_t len, int radix) {
  assert(radix >= 2 && radix <= 36);
  /* Each digit after the leading ones adds at least floor(log2(radix)). */
  size_t digit_bits = 1;
  while (((size_t)2 << digit_bits) <= (size_t)radix)
    digit_bits++;
  size_t lead = len > 0 && (s[0] == '+' || s[0] == '-') ? 1 : 0;
  while (lead < len && s[lead] == '0')
    lead++;
  size_t significant = len - lead;
  if (len == SIZE_MAX ||
      (significant > 1 && (significant - 1 > SIZE_MAX / digit_bits ||
                           !allows((significant - 1) * digit_bits + 1))))
    return false;
  char *z = malloc(len + 1);
  if (z == NULL)
    return false;
  memcpy(z, s, len);
  z[len] = '\0';

  /* The parser takes no plus sign. */
  const char *digits = z;
  if (*digits == '+')
    digits++;
  mp_err err = mp_read_radix(&r->n, digits, radix);
  free(z);
  assert(err != MP_VAL);
  return finish(err, r);
}

bool bigint_ascii_length(const bigint *a, int radix, size_t *len) {
  assert(radix >= 2 && radix <= 36);
  int size;
  if (mp_radix_size(&a->n, radix, &size) != MP_OKAY)
    return false;
  assert(size >= 2);
  *len = (size_t)size - 1;
  return true;
}

bool bigint_to_ascii(const bigint *a, int radix, char *dst) {
  size_t len;
  if (!bigint_ascii_length(a, radix, &len))
    return false;
  if (mp_to_radix(&a->n, dst, len + 1, NULL, radix) != MP_OKAY)
    return false;
  for (size_t i = 0; i < len; i++) {
    if (dst[i] >= 'A' && dst[i] <= 'Z')
      dst[i] = (char)(dst[i] - 'A' + 'a');
  }
  return true;
}
