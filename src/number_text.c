#include "number_text.h"

#include "arith.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

/* Larger exponents of exact decimals are an implementation restriction. */
#define EXACT_EXPONENT_LIMIT 10000L

/* Exponents are read up to this magnitude, which keeps the sums small. */
#define EXPONENT_SATURATION 1000000000L

static scheme_status status_of(bool ok)
{
    return ok ? SCHEME_OK : SCHEME_ERROR_OUT_OF_MEMORY;
}

static bool is_valid_radix(int radix)
{
    return radix == 2 || radix == 8 || radix == 10 || radix == 16;
}

/* Sets r to 10^e for e >= 0. */
static bool set_power_of_ten(bigint *r, long e)
{
    bigint_set_int(r, 10);
    return bigint_pow(r, r, (int)e);
}

typedef struct {
    char *data;
    size_t len;
    size_t cap;
} text;

/* Makes room for extra bytes and a terminating NUL. */
static bool reserve(text *t, size_t extra)
{
    if (t->cap - t->len > extra)
        return true;
    size_t cap = t->cap != 0 ? t->cap : 32;
    while (cap - t->len <= extra)
        cap *= 2;
    char *data = realloc(t->data, cap);
    if (data == NULL)
        return false;
    t->data = data;
    t->cap = cap;
    return true;
}

static bool append(text *t, const char *s, size_t n)
{
    if (!reserve(t, n))
        return false;
    memcpy(t->data + t->len, s, n);
    t->len += n;
    t->data[t->len] = '\0';
    return true;
}

static bool append_char(text *t, char c)
{
    return append(t, &c, 1);
}

static bool append_long(text *t, long n)
{
    char buf[24];
    size_t i = sizeof(buf);
    unsigned long m = n < 0 ? -(unsigned long)n : (unsigned long)n;
    do {
        buf[--i] = (char)('0' + m % 10);
        m /= 10;
    } while (m != 0);
    if (n < 0)
        buf[--i] = '-';
    return append(t, buf + i, sizeof(buf) - i);
}

static bool append_integer(text *t, scheme_value v, int radix)
{
    if (scheme_is_fixnum(v)) {
        static const char digits[] = "0123456789abcdef";
        intptr_t n = scheme_fixnum_value(v);
        uintmax_t m = n < 0 ? -(uintmax_t)n : (uintmax_t)n;
        char buf[72];
        size_t i = sizeof(buf);
        do {
            buf[--i] = digits[m % (unsigned)radix];
            m /= (unsigned)radix;
        } while (m != 0);
        if (n < 0)
            buf[--i] = '-';
        return append(t, buf + i, sizeof(buf) - i);
    }
    size_t len;
    if (!bigint_ascii_length(scheme_bignum_value(v), radix, &len)
        || !reserve(t, len)
        || !bigint_to_ascii(scheme_bignum_value(v), radix, t->data + t->len))
        return false;
    t->len += len;
    return true;
}

/* sign(n/d - 10^j), using num and den as scratch space. */
static bool compare_power_of_ten(const bigint *n, const bigint *d, long j,
                                 bigint *num, bigint *den, int *out)
{
    if (!set_power_of_ten(den, labs(j)))
        return false;
    if (j >= 0) {
        if (!bigint_mul(num, d, den))
            return false;
        *out = bigint_compare(n, num);
    } else {
        if (!bigint_mul(num, n, den))
            return false;
        *out = bigint_compare(num, d);
    }
    return true;
}

/*
 * Finds the fewest decimal digits that read back as x > 0, which is finite.
 * For each length, the nearest decimal is the best candidate. The value is
 * 0.d1d2... times 10^(*exponent + 1).
 */
static bool shortest_decimal(double x, char digits[18], int *count,
                             long *exponent)
{
    int e2;
    double fraction = frexp(x, &e2);
    intmax_t mantissa = (intmax_t)ldexp(fraction, 53);
    e2 -= 53;

    bigint *b[7];
    if (!scheme__new_bigints(b, 7))
        return false;
    bigint *n = b[0], *d = b[1], *num = b[2], *den = b[3], *q = b[4];
    bigint *r = b[5], *scratch = b[6];
    bigint_set_int(n, mantissa);
    bigint_set_int(d, 1);
    bool ok = e2 >= 0 ? bigint_shift_left(n, n, (size_t)e2)
                      : bigint_shift_left(d, d, (size_t)-e2);

    /* Find k with 10^k <= x < 10^(k+1). */
    long k = (long)floor(log10(x));
    int c = 0;
    while (ok && (ok = compare_power_of_ten(n, d, k + 1, num, den, &c))
           && c >= 0)
        k++;
    while (ok && (ok = compare_power_of_ten(n, d, k, num, den, &c)) && c < 0)
        k--;

    long t = 0;
    int p;
    for (p = 1; ok && p <= 17; p++) {
        /* q = x / 10^t rounded to p digits, half to even. */
        t = k - p + 1;
        ok = set_power_of_ten(scratch, labs(t));
        if (ok && t >= 0)
            ok = bigint_copy(num, n) && bigint_mul(den, d, scratch);
        else if (ok)
            ok = bigint_mul(num, n, scratch) && bigint_copy(den, d);
        ok = ok && bigint_divide_truncate(q, r, num, den)
             && bigint_shift_left(r, r, 1);
        if (!ok)
            break;
        c = bigint_compare(r, den);
        if (c > 0 || (c == 0 && !bigint_is_even(q))) {
            bigint_set_int(scratch, 1);
            ok = bigint_add(q, q, scratch);
        }
        /* Rounding up to 10^p leaves a one followed by zeros. */
        ok = ok && set_power_of_ten(scratch, p);
        if (ok && bigint_compare(q, scratch) == 0) {
            bigint_set_int(scratch, 10);
            ok = bigint_divide_truncate(q, NULL, q, scratch);
            t++;
        }

        double y = 0.0;
        ok = ok && set_power_of_ten(scratch, labs(t));
        if (ok && t >= 0) {
            bigint_set_int(den, 1);
            ok = bigint_mul(num, q, scratch);
        } else if (ok) {
            ok = bigint_copy(num, q) && bigint_copy(den, scratch);
        }
        ok = ok && scheme__ratio_to_double(num, den, &y);
        if (ok && y == x)
            break;
    }
    if (ok) {
        int len = p > 17 ? 17 : p;
        uint64_t v = (uint64_t)bigint_get_int(q);
        for (int i = len - 1; i >= 0; i--) {
            digits[i] = (char)('0' + v % 10);
            v /= 10;
        }
        *exponent = t + len - 1;
        while (len > 1 && digits[len - 1] == '0')
            len--;
        *count = len;
    }
    scheme__free_bigints(b, 7);
    return ok;
}

static bool append_zeros(text *t, long n)
{
    for (long i = 0; i < n; i++) {
        if (!append_char(t, '0'))
            return false;
    }
    return true;
}

static bool append_flonum(text *t, double x)
{
    if (isnan(x))
        return append(t, "+nan.0", 6);
    if (isinf(x))
        return append(t, x > 0 ? "+inf.0" : "-inf.0", 6);
    if (signbit(x) && !append_char(t, '-'))
        return false;
    x = fabs(x);
    if (x == 0.0)
        return append(t, "0.0", 3);

    char digits[18];
    int count;
    long e;
    if (!shortest_decimal(x, digits, &count, &e))
        return false;
    if (e >= 0 && e < 21) {
        long whole = e + 1;
        if (whole >= count) {
            return append(t, digits, (size_t)count)
                   && append_zeros(t, whole - count) && append(t, ".0", 2);
        }
        return append(t, digits, (size_t)whole) && append_char(t, '.')
               && append(t, digits + whole, (size_t)(count - whole));
    }
    if (e < 0 && e >= -7) {
        return append(t, "0.", 2) && append_zeros(t, -e - 1)
               && append(t, digits, (size_t)count);
    }
    return append_char(t, digits[0])
           && (count == 1
               || (append_char(t, '.')
                   && append(t, digits + 1, (size_t)(count - 1))))
           && append_char(t, 'e') && append_long(t, e);
}

static bool append_real(text *t, scheme_value x, int radix)
{
    if (scheme_is_flonum(x))
        return append_flonum(t, scheme_flonum_value(x));
    if (scheme_is_ratnum(x)) {
        return append_integer(t, scheme_ratnum_numerator(x), radix)
               && append_char(t, '/')
               && append_integer(t, scheme_ratnum_denominator(x), radix);
    }
    return append_integer(t, x, radix);
}

static scheme_status to_ascii_impl(scheme_value z, int radix, text *t)
{
    if (!scheme_is_number(z))
        return SCHEME_ERROR_WRONG_TYPE;
    if (!is_valid_radix(radix))
        return SCHEME_ERROR_OUT_OF_RANGE;
    if (radix != 10 && !scheme_is_exact(z))
        return SCHEME_ERROR_RESTRICTION;
    if (!scheme_is_compnum(z))
        return status_of(append_real(t, z, radix));

    if (!append_real(t, scheme_compnum_real(z), radix))
        return SCHEME_ERROR_OUT_OF_MEMORY;
    size_t start = t->len;
    if (!append_real(t, scheme_compnum_imag(z), radix))
        return SCHEME_ERROR_OUT_OF_MEMORY;
    if (t->data[start] != '-' && t->data[start] != '+') {
        if (!reserve(t, 1))
            return SCHEME_ERROR_OUT_OF_MEMORY;
        memmove(t->data + start + 1, t->data + start, t->len - start + 1);
        t->data[start] = '+';
        t->len++;
    }
    return status_of(append_char(t, 'i'));
}

scheme_status scheme_number_to_ascii(scheme_gc *gc, scheme_value z, int radix,
                                     char **out, size_t *len)
{
    text t = { NULL, 0, 0 };
    scheme_status s = to_ascii_impl(z, radix, &t);
    if (s == SCHEME_ERROR_OUT_OF_MEMORY) {
        free(t.data);
        t = (text){ NULL, 0, 0 };
        SCHEME_GC_PROTECT(gc, z);
        scheme_gc_collect(gc);
        SCHEME_GC_UNPROTECT(gc, z);
        s = to_ascii_impl(z, radix, &t);
    }
    if (s != SCHEME_OK) {
        free(t.data);
        return s;
    }
    *out = t.data;
    *len = t.len;
    return SCHEME_OK;
}

typedef struct {
    scheme_gc *gc;
    const uint8_t *s;
    size_t len;
    size_t pos;
    int radix;
    /* 'e', 'i', or 0 without a prefix. */
    char exactness;
    /* Only the syntax is checked; numbers stand in as 0. */
    bool dry;
} parser;

static uint8_t ascii_lower(uint8_t c)
{
    return c >= 'A' && c <= 'Z' ? (uint8_t)(c - 'A' + 'a') : c;
}

static bool at(const parser *p, size_t i, char c)
{
    return i < p->len && ascii_lower(p->s[i]) == (uint8_t)c;
}

static bool at_sign(const parser *p, size_t i)
{
    return at(p, i, '+') || at(p, i, '-');
}

static int digit_value(uint8_t c)
{
    c = ascii_lower(c);
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    return -1;
}

static bool is_digit_in(const parser *p, size_t i, int radix)
{
    if (i >= p->len)
        return false;
    int v = digit_value(p->s[i]);
    return v >= 0 && v < radix;
}

static const char *chars(const parser *p, size_t i)
{
    return (const char *)p->s + i;
}

/* Builds ±n/d with the requested exactness; d must be positive. */
static scheme_status make_ratio(parser *p, bigint *n, bigint *d,
                                bool negative, bool inexact,
                                scheme_value *out)
{
    if (inexact) {
        double x;
        bool ok = scheme__ratio_to_double(n, d, &x);
        bigint_free(n);
        bigint_free(d);
        if (!ok)
            return SCHEME_ERROR_OUT_OF_MEMORY;
        return status_of(scheme_make_flonum(p->gc, negative ? -x : x, out));
    }
    if ((negative && !bigint_neg(n, n)) || !scheme__reduce(n, d)) {
        bigint_free(n);
        bigint_free(d);
        return SCHEME_ERROR_OUT_OF_MEMORY;
    }
    return status_of(scheme__make_rational_from_bigints(p->gc, n, d, out));
}

/* An integer, or a fraction if den_len is not zero. */
static scheme_status make_fraction(parser *p, size_t num, size_t num_len,
                                   size_t den, size_t den_len, bool negative,
                                   scheme_value *out)
{
    if (p->dry) {
        size_t k = 0;
        while (k < den_len && chars(p, den)[k] == '0')
            k++;
        *out = den_len > 0 && k == den_len ? scheme_false()
                                           : scheme_make_fixnum(0);
        return SCHEME_OK;
    }
    bigint *b[2];
    if (!scheme__new_bigints(b, 2))
        return SCHEME_ERROR_OUT_OF_MEMORY;
    bool ok = bigint_from_ascii(b[0], chars(p, num), num_len, p->radix);
    if (den_len == 0)
        bigint_set_int(b[1], 1);
    else
        ok = ok && bigint_from_ascii(b[1], chars(p, den), den_len, p->radix);
    if (!ok) {
        scheme__free_bigints(b, 2);
        return SCHEME_ERROR_OUT_OF_MEMORY;
    }
    if (bigint_sign(b[1]) == 0) {
        scheme__free_bigints(b, 2);
        *out = scheme_false();
        return SCHEME_OK;
    }
    return make_ratio(p, b[0], b[1], negative, p->exactness == 'i', out);
}

/* The decimal with the given integer and fraction digits times 10^exp. */
static scheme_status make_decimal(parser *p, size_t whole, size_t whole_len,
                                  size_t fraction, size_t fraction_len,
                                  long exponent, bool negative,
                                  scheme_value *out)
{
    size_t total = whole_len + fraction_len;
    char *digits = malloc(total);
    if (digits == NULL)
        return SCHEME_ERROR_OUT_OF_MEMORY;
    memcpy(digits, chars(p, whole), whole_len);
    memcpy(digits + whole_len, chars(p, fraction), fraction_len);
    size_t lead = 0;
    while (lead < total && digits[lead] == '0')
        lead++;
    size_t significant = total - lead;
    long e = exponent - (long)fraction_len;
    bool exact = p->exactness == 'e';

    scheme_status s = SCHEME_OK;
    double special = -1.0;
    if (significant == 0)
        special = 0.0;
    else if (exact && labs(e) > EXACT_EXPONENT_LIMIT && !p->dry)
        s = SCHEME_ERROR_RESTRICTION;
    else if (!exact && e + (long)significant > 310)
        special = HUGE_VAL;
    else if (!exact && e + (long)significant < -400)
        special = 0.0;

    if (s == SCHEME_OK && special >= 0.0) {
        if (exact)
            *out = scheme_make_fixnum(0);
        else
            s = status_of(scheme_make_flonum(p->gc,
                                             negative ? -special : special,
                                             out));
    } else if (s == SCHEME_OK && p->dry) {
        *out = scheme_make_fixnum(0);
    } else if (s == SCHEME_OK) {
        bigint *b[3];
        bool ok = scheme__new_bigints(b, 3)
                  && bigint_from_ascii(b[0], digits + lead, significant, 10)
                  && set_power_of_ten(b[2], labs(e));
        if (ok) {
            bigint_set_int(b[1], 1);
            ok = e >= 0 ? bigint_mul(b[0], b[0], b[2])
                        : bigint_copy(b[1], b[2]);
        }
        bigint_free(b[2]);
        if (ok) {
            s = make_ratio(p, b[0], b[1], negative, !exact, out);
        } else {
            scheme__free_bigints(b, 2);
            s = SCHEME_ERROR_OUT_OF_MEMORY;
        }
    }
    free(digits);
    return s;
}

/* Parses an unsigned real; *out is #f if there is none. */
static scheme_status parse_ureal(parser *p, bool negative, scheme_value *out)
{
    *out = scheme_false();
    size_t start = p->pos, i = start;
    while (is_digit_in(p, i, p->radix))
        i++;
    if (i > start && at(p, i, '/')) {
        size_t den = i + 1, j = den;
        while (is_digit_in(p, j, p->radix))
            j++;
        if (j == den)
            return SCHEME_OK;
        p->pos = j;
        return make_fraction(p, start, i - start, den, j - den, negative,
                             out);
    }
    if (p->radix == 10) {
        size_t end = i, fraction = i, fraction_end = i;
        bool decimal = false;
        if (at(p, i, '.')) {
            fraction = fraction_end = i + 1;
            while (is_digit_in(p, fraction_end, 10))
                fraction_end++;
            if (i == start && fraction_end == fraction)
                return SCHEME_OK;
            end = fraction_end;
            decimal = true;
        }
        long exponent = 0;
        if (end > start && at(p, end, 'e')) {
            size_t j = end + 1;
            bool exponent_negative = at(p, j, '-');
            if (at_sign(p, j))
                j++;
            size_t first = j;
            while (is_digit_in(p, j, 10)) {
                exponent = exponent * 10 + digit_value(p->s[j]);
                if (exponent > EXPONENT_SATURATION)
                    exponent = EXPONENT_SATURATION;
                j++;
            }
            if (j > first) {
                end = j;
                decimal = true;
                if (exponent_negative)
                    exponent = -exponent;
            }
        }
        if (decimal) {
            p->pos = end;
            return make_decimal(p, start, i - start, fraction,
                                fraction_end - fraction, exponent, negative,
                                out);
        }
    }
    if (i == start)
        return SCHEME_OK;
    p->pos = i;
    return make_fraction(p, start, i - start, 0, 0, negative, out);
}

/* Parses an infinity, a NaN or a signed real; *out is #f if none. */
static scheme_status parse_real(parser *p, scheme_value *out)
{
    *out = scheme_false();
    size_t i = p->pos;
    if (!at_sign(p, i))
        return parse_ureal(p, false, out);

    bool negative = at(p, i, '-');
    static const char *const forms[] = { "inf.0", "nan.0" };
    for (size_t f = 0; f < 2; f++) {
        size_t j = 0;
        while (forms[f][j] != '\0' && at(p, i + 1 + j, forms[f][j]))
            j++;
        if (forms[f][j] != '\0')
            continue;
        if (p->exactness == 'e')
            return SCHEME_OK;
        p->pos = i + 1 + j;
        double x = f == 0 ? HUGE_VAL : NAN;
        return status_of(scheme_make_flonum(p->gc, negative ? -x : x, out));
    }
    p->pos = i + 1;
    scheme_status s = parse_ureal(p, negative, out);
    if (s == SCHEME_OK && scheme_is_eq(*out, scheme_false()))
        p->pos = i;
    return s;
}

/* The imaginary unit of +i and -i, with the requested exactness. */
static scheme_status unit(parser *p, bool negative, scheme_value *out)
{
    if (p->exactness == 'i')
        return status_of(scheme_make_flonum(p->gc, negative ? -1.0 : 1.0,
                                            out));
    *out = scheme_make_fixnum(negative ? -1 : 1);
    return SCHEME_OK;
}

static bool is_false(scheme_value v)
{
    return scheme_is_eq(v, scheme_false());
}

static scheme_status parse_complex(parser *p, scheme_value *out)
{
    *out = scheme_false();
    size_t start = p->pos;
    bool signed_start = at_sign(p, start);
    scheme_value t[2] = { scheme_false(), scheme_false() };
    SCHEME_GC_PROTECT_ARRAY(p->gc, t);
    scheme_status s;

    if (signed_start && start + 2 == p->len && at(p, start + 1, 'i')) {
        s = unit(p, at(p, start, '-'), &t[1]);
        if (s == SCHEME_OK)
            s = status_of(scheme_make_rectangular(
                p->gc, scheme_make_fixnum(0), t[1], out));
    } else if ((s = parse_real(p, &t[0])) != SCHEME_OK || is_false(t[0])) {
        /* Not a number. */
    } else if (p->pos == p->len) {
        *out = t[0];
    } else if (at(p, p->pos, '@')) {
        p->pos++;
        s = parse_real(p, &t[1]);
        if (s == SCHEME_OK && !is_false(t[1]) && p->pos == p->len)
            s = scheme_make_polar(p->gc, t[0], t[1], out);
    } else if (at_sign(p, p->pos)) {
        size_t i = p->pos;
        if (i + 2 == p->len && at(p, i + 1, 'i')) {
            s = unit(p, at(p, i, '-'), &t[1]);
            p->pos = i + 1;
        } else {
            s = parse_real(p, &t[1]);
        }
        if (s == SCHEME_OK && !is_false(t[1]) && at(p, p->pos, 'i')
            && p->pos + 1 == p->len)
            s = status_of(scheme_make_rectangular(p->gc, t[0], t[1], out));
    } else if (signed_start && at(p, p->pos, 'i') && p->pos + 1 == p->len) {
        s = status_of(scheme_make_rectangular(p->gc, scheme_make_fixnum(0),
                                              t[0], out));
    }
    SCHEME_GC_UNPROTECT(p->gc, t);
    return s;
}

static scheme_status from_utf8_impl(scheme_gc *gc, const uint8_t *s,
                                    size_t len, int radix, scheme_value *out)
{
    parser p = { gc, s, len, 0, radix, 0, false };
    *out = scheme_false();
    bool have_radix = false;
    while (at(&p, p.pos, '#')) {
        uint8_t c = p.pos + 1 < len ? ascii_lower(s[p.pos + 1]) : 0;
        if (c == 'e' || c == 'i') {
            if (p.exactness != 0)
                return SCHEME_OK;
            p.exactness = (char)c;
        } else if (c == 'b' || c == 'o' || c == 'd' || c == 'x') {
            if (have_radix)
                return SCHEME_OK;
            have_radix = true;
            p.radix = c == 'b' ? 2 : c == 'o' ? 8 : c == 'd' ? 10 : 16;
        } else {
            return SCHEME_OK;
        }
        p.pos += 2;
    }
    if (p.pos == len)
        return SCHEME_OK;

    /* Checking the syntax first spares computing parts of a non-number. */
    parser dry = p;
    dry.dry = true;
    scheme_value z = scheme_false();
    scheme_status st = parse_complex(&dry, &z);
    if (st != SCHEME_OK || is_false(z))
        return st;
    st = parse_complex(&p, &z);
    if (st != SCHEME_OK || is_false(z))
        return st;
    /* A polar form computes an inexact value from exact parts. */
    if (p.exactness == 'e' && !scheme_is_exact(z)) {
        if (!scheme_is_finite(z))
            return SCHEME_OK;
        return scheme_exact(gc, z, out);
    }
    *out = z;
    return SCHEME_OK;
}

scheme_status scheme_number_from_utf8(scheme_gc *gc, const uint8_t *s,
                                      size_t len, int radix,
                                      scheme_value *out)
{
    if (!is_valid_radix(radix))
        return SCHEME_ERROR_OUT_OF_RANGE;
    scheme_value r = scheme_false();
    scheme_status st = from_utf8_impl(gc, s, len, radix, &r);
    if (st == SCHEME_ERROR_OUT_OF_MEMORY) {
        scheme_gc_collect(gc);
        st = from_utf8_impl(gc, s, len, radix, &r);
    }
    if (st == SCHEME_OK)
        *out = r;
    return st;
}
