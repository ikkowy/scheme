#include "builtins.h"

#include "number.h"
#include "port.h"

#include <string.h>

scheme_status scheme__index(scheme_vm *vm, const scheme_value *args,
                            size_t index, size_t limit, size_t *out)
{
    scheme_value v = args[index];
    if (!scheme_is_exact_integer(v))
        return scheme__vm_bad_argument(vm, index, SCHEME_ERROR_WRONG_TYPE);
    if (!scheme_is_fixnum(v) || scheme_fixnum_value(v) < 0
        || (uintmax_t)scheme_fixnum_value(v) > limit)
        return scheme__vm_bad_argument(vm, index, SCHEME_ERROR_OUT_OF_RANGE);
    *out = (size_t)scheme_fixnum_value(v);
    return SCHEME_OK;
}

scheme_status scheme__element(scheme_vm *vm, const scheme_value *args,
                              size_t index, size_t length, size_t *out)
{
    if (length > 0)
        return scheme__index(vm, args, index, length - 1, out);
    scheme_status s = scheme__index(vm, args, index, 0, out);
    return s != SCHEME_OK ? s
                          : scheme__vm_bad_argument(vm, index,
                                                    SCHEME_ERROR_OUT_OF_RANGE);
}

scheme_status scheme__range(scheme_vm *vm, const scheme_value *args,
                            size_t argc, size_t index, size_t length,
                            size_t *start, size_t *end)
{
    *start = 0;
    *end = length;
    scheme_status s = SCHEME_OK;
    if (argc > index + 1)
        s = scheme__index(vm, args, index + 1, length, end);
    if (s == SCHEME_OK && argc > index)
        s = scheme__index(vm, args, index, *end, start);
    return s;
}

scheme_value scheme__port_argument(scheme_vm *vm, const scheme_value *args,
                                   size_t argc, size_t index,
                                   scheme__vm_register r)
{
    return argc > index ? args[index] : scheme__vm_get(vm, r);
}

bool scheme__list_length(scheme_value v, size_t *out)
{
    size_t n = 0;
    scheme_value slow = v;
    while (scheme_is_pair(v)) {
        v = scheme_cdr(v);
        n++;
        if (n % 2 == 0) {
            slow = scheme_cdr(slow);
            if (scheme_is_eq(slow, v) && scheme_is_pair(v))
                return false;
        }
    }
    *out = n;
    return scheme_is_empty_list(v);
}

bool scheme__list_from(scheme_gc *gc, const scheme_value *values,
                       size_t count, scheme_value *out)
{
    scheme_value list = scheme_empty_list();
    SCHEME_GC_PROTECT(gc, list);
    bool ok = true;
    for (size_t k = count; ok && k-- > 0;)
        ok = scheme_make_pair(gc, values[k], list, &list);
    SCHEME_GC_UNPROTECT(gc, list);
    if (ok)
        *out = list;
    return ok;
}

static bool is_eqv_number(scheme_value a, scheme_value b)
{
    if (scheme_is_flonum(a) && scheme_is_flonum(b)) {
        double x = scheme_flonum_value(a), y = scheme_flonum_value(b);
        return memcmp(&x, &y, sizeof(x)) == 0;
    }
    if (scheme_is_bignum(a) && scheme_is_bignum(b))
        return bigint_compare(scheme_bignum_value(a),
                              scheme_bignum_value(b)) == 0;
    if (scheme_is_ratnum(a) && scheme_is_ratnum(b))
        return scheme__is_eqv(scheme_ratnum_numerator(a),
                              scheme_ratnum_numerator(b))
               && scheme__is_eqv(scheme_ratnum_denominator(a),
                                 scheme_ratnum_denominator(b));
    if (scheme_is_compnum(a) && scheme_is_compnum(b))
        return scheme__is_eqv(scheme_compnum_real(a), scheme_compnum_real(b))
               && scheme__is_eqv(scheme_compnum_imag(a),
                                 scheme_compnum_imag(b));
    return false;
}

bool scheme__is_eqv(scheme_value a, scheme_value b)
{
    if (scheme_is_eq(a, b))
        return true;
    /* Numbers are normalized, so equal ones have the same representation. */
    return scheme_is_number(a) && scheme_is_number(b)
           && is_eqv_number(a, b);
}
