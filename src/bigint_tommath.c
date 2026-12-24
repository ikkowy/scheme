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

bigint *bigint_new(void)
{
    bigint *a = malloc(sizeof(*a));
    if (a == NULL)
        return NULL;
    if (mp_init(&a->n) != MP_OKAY) {
        free(a);
        return NULL;
    }
    return a;
}

void bigint_free(bigint *a)
{
    if (a == NULL)
        return;
    mp_clear(&a->n);
    free(a);
}

size_t bigint_memory_size(const bigint *a)
{
    return sizeof(*a) + (size_t)a->n.alloc * sizeof(mp_digit);
}

bool bigint_copy(bigint *r, const bigint *a)
{
    return mp_copy(&a->n, &r->n) == MP_OKAY;
}

void bigint_set_int(bigint *r, intmax_t n)
{
    mp_set_i64(&r->n, n);
}

bool bigint_is_int(const bigint *a)
{
    int bits = mp_count_bits(&a->n);
    if (bits < 64)
        return true;
    return bits == 64 && mp_isneg(&a->n)
           && mp_get_mag_u64(&a->n) == (uint64_t)1 << 63;
}

intmax_t bigint_get_int(const bigint *a)
{
    assert(bigint_is_int(a));
    uint64_t mag = mp_get_mag_u64(&a->n);
    if (!mp_isneg(&a->n))
        return (intmax_t)mag;
    return mag == (uint64_t)1 << 63 ? INTMAX_MIN : -(intmax_t)mag;
}

int bigint_sign(const bigint *a)
{
    if (mp_iszero(&a->n))
        return 0;
    return mp_isneg(&a->n) ? -1 : 1;
}

int bigint_compare(const bigint *a, const bigint *b)
{
    switch (mp_cmp(&a->n, &b->n)) {
    case MP_LT:
        return -1;
    case MP_GT:
        return 1;
    default:
        return 0;
    }
}

bool bigint_is_even(const bigint *a)
{
    return mp_iseven(&a->n);
}

size_t bigint_bit_length(const bigint *a)
{
    return (size_t)mp_count_bits(&a->n);
}

bool bigint_add(bigint *r, const bigint *a, const bigint *b)
{
    return mp_add(&a->n, &b->n, &r->n) == MP_OKAY;
}

bool bigint_sub(bigint *r, const bigint *a, const bigint *b)
{
    return mp_sub(&a->n, &b->n, &r->n) == MP_OKAY;
}

bool bigint_mul(bigint *r, const bigint *a, const bigint *b)
{
    return mp_mul(&a->n, &b->n, &r->n) == MP_OKAY;
}

bool bigint_neg(bigint *r, const bigint *a)
{
    return mp_neg(&a->n, &r->n) == MP_OKAY;
}

bool bigint_abs(bigint *r, const bigint *a)
{
    return mp_abs(&a->n, &r->n) == MP_OKAY;
}

bool bigint_divide_truncate(bigint *q, bigint *rem, const bigint *a,
                            const bigint *b)
{
    assert(!mp_iszero(&b->n));
    assert(q == NULL || q != rem);
    return mp_div(&a->n, &b->n, q != NULL ? &q->n : NULL,
                  rem != NULL ? &rem->n : NULL)
           == MP_OKAY;
}

bool bigint_shift_left(bigint *r, const bigint *a, size_t bits)
{
    assert(bits <= INT_MAX);
    return mp_mul_2d(&a->n, (int)bits, &r->n) == MP_OKAY;
}

bool bigint_gcd(bigint *r, const bigint *a, const bigint *b)
{
    return mp_gcd(&a->n, &b->n, &r->n) == MP_OKAY;
}

bool bigint_pow(bigint *r, const bigint *a, int exponent)
{
    assert(exponent >= 0);
    return mp_expt_n(&a->n, exponent, &r->n) == MP_OKAY;
}

bool bigint_sqrt(bigint *r, const bigint *a)
{
    assert(!mp_isneg(&a->n));
    return mp_sqrt(&a->n, &r->n) == MP_OKAY;
}

bool bigint_from_ascii(bigint *r, const char *s, size_t len, int radix)
{
    assert(radix >= 2 && radix <= 36);
    if (len == SIZE_MAX)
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
    return err == MP_OKAY;
}

bool bigint_ascii_length(const bigint *a, int radix, size_t *len)
{
    assert(radix >= 2 && radix <= 36);
    int size;
    if (mp_radix_size(&a->n, radix, &size) != MP_OKAY)
        return false;
    assert(size >= 2);
    *len = (size_t)size - 1;
    return true;
}

bool bigint_to_ascii(const bigint *a, int radix, char *dst)
{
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
