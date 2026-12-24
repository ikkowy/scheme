/* Numerical operations. */

#include "builtins.h"

#include "arith.h"
#include "number_text.h"
#include "str.h"

#include <stdlib.h>

#define PRIMITIVE(name)                                                    \
    static scheme_status name(scheme_vm *vm, scheme_value *args,           \
                              size_t argc, scheme_value *result)

typedef scheme_status binary_fn(scheme_gc *, scheme_value, scheme_value,
                                scheme_value *);
typedef scheme_status unary_fn(scheme_gc *, scheme_value, scheme_value *);

static scheme_status expect_all(scheme_vm *vm, const scheme_value *args,
                                size_t argc, bool (*is_kind)(scheme_value))
{
    for (size_t k = 0; k < argc; k++) {
        if (!is_kind(args[k]))
            return scheme__vm_bad_argument(vm, k, SCHEME_ERROR_WRONG_TYPE);
    }
    return SCHEME_OK;
}

/*
 * Checks every argument, then combines them from index first on, from left
 * to right, starting with init.
 */
static scheme_status fold(scheme_vm *vm, const scheme_value *args,
                          size_t argc, size_t first, scheme_value init,
                          binary_fn *fn, bool (*is_kind)(scheme_value),
                          scheme_value *result)
{
    scheme_status s = expect_all(vm, args, argc, is_kind);
    scheme_value acc = init;
    for (size_t k = first; k < argc && s == SCHEME_OK; k++)
        s = fn(scheme__vm_gc(vm), acc, args[k], &acc);
    if (s == SCHEME_OK)
        *result = acc;
    return s;
}

/* Folding from the first argument keeps the sign of (+ -0.0 -0.0). */
PRIMITIVE(p_add)
{
    return fold(vm, args, argc, argc > 0 ? 1 : 0,
                argc > 0 ? args[0] : scheme_make_fixnum(0), scheme_add,
                scheme_is_number, result);
}

PRIMITIVE(p_multiply)
{
    return fold(vm, args, argc, argc > 0 ? 1 : 0,
                argc > 0 ? args[0] : scheme_make_fixnum(1), scheme_multiply,
                scheme_is_number, result);
}

PRIMITIVE(p_subtract)
{
    if (argc == 1) {
        scheme_status s = scheme__expect(vm, scheme_is_number(args[0]), 0);
        return s != SCHEME_OK ? s
                              : scheme_negate(scheme__vm_gc(vm), args[0],
                                              result);
    }
    return fold(vm, args, argc, 1, args[0], scheme_subtract,
                scheme_is_number, result);
}

PRIMITIVE(p_divide)
{
    if (argc == 1)
        return fold(vm, args, argc, 0, scheme_make_fixnum(1), scheme_divide,
                    scheme_is_number, result);
    return fold(vm, args, argc, 1, args[0], scheme_divide, scheme_is_number,
                result);
}

static scheme_status compare_chain(scheme_vm *vm, scheme_value *args,
                                   size_t argc, int accept,
                                   scheme_value *result)
{
    scheme_status s = expect_all(vm, args, argc, scheme_is_real);
    bool holds = true;
    for (size_t k = 0; k + 1 < argc && s == SCHEME_OK; k++) {
        scheme_order order;
        s = scheme_compare(scheme__vm_gc(vm), args[k], args[k + 1], &order);
        if (s == SCHEME_OK && (order == SCHEME_ORDER_UNORDERED
                               || !(accept & (1 << (order + 1)))))
            holds = false;
    }
    *result = scheme_make_boolean(holds);
    return s;
}

enum { LESS = 1, EQUAL = 2, GREATER = 4 };

PRIMITIVE(p_number_eq)
{
    scheme_status s = expect_all(vm, args, argc, scheme_is_number);
    bool holds = true;
    for (size_t k = 0; k + 1 < argc && s == SCHEME_OK; k++) {
        bool equal = true;
        s = scheme_number_equal(scheme__vm_gc(vm), args[k], args[k + 1],
                                &equal);
        if (!equal)
            holds = false;
    }
    *result = scheme_make_boolean(holds);
    return s;
}

PRIMITIVE(p_less)
{
    return compare_chain(vm, args, argc, LESS, result);
}

PRIMITIVE(p_greater)
{
    return compare_chain(vm, args, argc, GREATER, result);
}

PRIMITIVE(p_less_equal)
{
    return compare_chain(vm, args, argc, LESS | EQUAL, result);
}

PRIMITIVE(p_greater_equal)
{
    return compare_chain(vm, args, argc, GREATER | EQUAL, result);
}

PRIMITIVE(p_max)
{
    return fold(vm, args, argc, 1, args[0], scheme_max, scheme_is_real,
                result);
}

PRIMITIVE(p_min)
{
    return fold(vm, args, argc, 1, args[0], scheme_min, scheme_is_real,
                result);
}

#define PREDICATE(name, test)                                              \
    PRIMITIVE(name)                                                        \
    {                                                                      \
        *result = scheme_make_boolean(test(args[0]));                      \
        return SCHEME_OK;                                                  \
    }

PREDICATE(p_number_p, scheme_is_number)
PREDICATE(p_real_p, scheme_is_real)
PREDICATE(p_rational_p, scheme_is_rational)
PREDICATE(p_integer_p, scheme_is_integer)
PREDICATE(p_exact_integer_p, scheme_is_exact_integer)

/* A predicate on numbers, or on reals if real is set. */
static scheme_status number_test(scheme_vm *vm, scheme_value *args,
                                 bool real, bool (*test)(scheme_value),
                                 scheme_value *result)
{
    bool ok = real ? scheme_is_real(args[0]) : scheme_is_number(args[0]);
    scheme_status s = scheme__expect(vm, ok, 0);
    if (s == SCHEME_OK)
        *result = scheme_make_boolean(test(args[0]));
    return s;
}

#define NUMBER_TEST(name, real, test)                                      \
    PRIMITIVE(name)                                                        \
    {                                                                      \
        return number_test(vm, args, real, test, result);                  \
    }

static bool is_inexact(scheme_value z)
{
    return !scheme_is_exact(z);
}

NUMBER_TEST(p_exact_p, false, scheme_is_exact)
NUMBER_TEST(p_inexact_p, false, is_inexact)
NUMBER_TEST(p_nan_p, false, scheme_is_nan)
NUMBER_TEST(p_infinite_p, false, scheme_is_infinite)
NUMBER_TEST(p_finite_p, false, scheme_is_finite)
NUMBER_TEST(p_zero_p, false, scheme_is_zero)
NUMBER_TEST(p_positive_p, true, scheme_is_positive)
NUMBER_TEST(p_negative_p, true, scheme_is_negative)

static scheme_status integer_test(scheme_vm *vm, scheme_value *args,
                                  bool (*test)(scheme_value),
                                  scheme_value *result)
{
    scheme_status s = scheme__expect(vm, scheme_is_integer(args[0]), 0);
    if (s == SCHEME_OK)
        *result = scheme_make_boolean(test(args[0]));
    return s;
}

PRIMITIVE(p_odd_p)
{
    return integer_test(vm, args, scheme_is_odd, result);
}

PRIMITIVE(p_even_p)
{
    return integer_test(vm, args, scheme_is_even, result);
}

#define UNARY(name, fn)                                                    \
    PRIMITIVE(name)                                                        \
    {                                                                      \
        return fn(scheme__vm_gc(vm), args[0], result);                     \
    }

#define BINARY(name, fn)                                                   \
    PRIMITIVE(name)                                                        \
    {                                                                      \
        return fn(scheme__vm_gc(vm), args[0], args[1], result);            \
    }

UNARY(p_abs, scheme_abs)
UNARY(p_numerator, scheme_numerator)
UNARY(p_denominator, scheme_denominator)
UNARY(p_floor, scheme_floor)
UNARY(p_ceiling, scheme_ceiling)
UNARY(p_truncate, scheme_truncate)
UNARY(p_round, scheme_round)
UNARY(p_exp, scheme_exp)
UNARY(p_sin, scheme_sin)
UNARY(p_cos, scheme_cos)
UNARY(p_tan, scheme_tan)
UNARY(p_asin, scheme_asin)
UNARY(p_acos, scheme_acos)
UNARY(p_square, scheme_square)
UNARY(p_sqrt, scheme_sqrt)
UNARY(p_magnitude, scheme_magnitude)
UNARY(p_angle, scheme_angle)
UNARY(p_exact, scheme_exact)
UNARY(p_inexact, scheme_inexact)
BINARY(p_rationalize, scheme_rationalize)
BINARY(p_expt, scheme_expt)
BINARY(p_make_polar, scheme_make_polar)

PRIMITIVE(p_log)
{
    if (argc == 2)
        return scheme_log_base(scheme__vm_gc(vm), args[0], args[1], result);
    return scheme_log(scheme__vm_gc(vm), args[0], result);
}

PRIMITIVE(p_atan)
{
    if (argc == 2)
        return scheme_atan2(scheme__vm_gc(vm), args[0], args[1], result);
    return scheme_atan(scheme__vm_gc(vm), args[0], result);
}

typedef scheme_status divide_fn(scheme_gc *, scheme_value, scheme_value,
                                scheme_value *, scheme_value *);

/* Integer division with both results, or one of them. */
static scheme_status divide(scheme_vm *vm, scheme_value *args, divide_fn *fn,
                            bool quotient, bool remainder,
                            scheme_value *result)
{
    scheme_gc *gc = scheme__vm_gc(vm);
    scheme_value out[2] = { scheme_false(), scheme_false() };
    SCHEME_GC_PROTECT_ARRAY(gc, out);
    scheme_status s = fn(gc, args[0], args[1], quotient ? &out[0] : NULL,
                         remainder ? &out[1] : NULL);
    if (s == SCHEME_OK) {
        if (quotient && remainder) {
            if (!scheme__make_values(gc, out, 2, result))
                s = SCHEME_ERROR_OUT_OF_MEMORY;
        } else {
            *result = quotient ? out[0] : out[1];
        }
    }
    SCHEME_GC_UNPROTECT(gc, out);
    return s;
}

PRIMITIVE(p_floor_divide)
{
    return divide(vm, args, scheme_floor_divide, true, true, result);
}

PRIMITIVE(p_floor_quotient)
{
    return divide(vm, args, scheme_floor_divide, true, false, result);
}

PRIMITIVE(p_floor_remainder)
{
    return divide(vm, args, scheme_floor_divide, false, true, result);
}

PRIMITIVE(p_truncate_divide)
{
    return divide(vm, args, scheme_truncate_divide, true, true, result);
}

PRIMITIVE(p_truncate_quotient)
{
    return divide(vm, args, scheme_truncate_divide, true, false, result);
}

PRIMITIVE(p_truncate_remainder)
{
    return divide(vm, args, scheme_truncate_divide, false, true, result);
}

PRIMITIVE(p_gcd)
{
    return fold(vm, args, argc, 0, scheme_make_fixnum(0), scheme_gcd,
                scheme_is_integer, result);
}

PRIMITIVE(p_lcm)
{
    return fold(vm, args, argc, 0, scheme_make_fixnum(1), scheme_lcm,
                scheme_is_integer, result);
}

PRIMITIVE(p_exact_integer_sqrt)
{
    scheme_gc *gc = scheme__vm_gc(vm);
    scheme_value out[2] = { scheme_false(), scheme_false() };
    SCHEME_GC_PROTECT_ARRAY(gc, out);
    scheme_status s = scheme_exact_integer_sqrt(gc, args[0], &out[0],
                                                &out[1]);
    if (s == SCHEME_OK && !scheme__make_values(gc, out, 2, result))
        s = SCHEME_ERROR_OUT_OF_MEMORY;
    SCHEME_GC_UNPROTECT(gc, out);
    return s;
}

PRIMITIVE(p_make_rectangular)
{
    scheme_status s = expect_all(vm, args, 2, scheme_is_real);
    if (s == SCHEME_OK
        && !scheme_make_rectangular(scheme__vm_gc(vm), args[0], args[1],
                                    result))
        s = SCHEME_ERROR_OUT_OF_MEMORY;
    return s;
}

PRIMITIVE(p_real_part)
{
    scheme_status s = scheme__expect(vm, scheme_is_number(args[0]), 0);
    if (s == SCHEME_OK)
        *result = scheme_real_part(args[0]);
    return s;
}

PRIMITIVE(p_imag_part)
{
    scheme_status s = scheme__expect(vm, scheme_is_number(args[0]), 0);
    if (s == SCHEME_OK)
        *result = scheme_imag_part(args[0]);
    return s;
}

static scheme_status radix_of(scheme_vm *vm, scheme_value *args, size_t argc,
                              int *radix)
{
    *radix = 10;
    if (argc < 2)
        return SCHEME_OK;
    scheme_value r = args[1];
    if (!scheme_is_fixnum(r))
        return scheme__vm_bad_argument(vm, 1, SCHEME_ERROR_WRONG_TYPE);
    intptr_t n = scheme_fixnum_value(r);
    if (n != 2 && n != 8 && n != 10 && n != 16)
        return scheme__vm_bad_argument(vm, 1, SCHEME_ERROR_OUT_OF_RANGE);
    *radix = (int)n;
    return SCHEME_OK;
}

PRIMITIVE(p_number_to_string)
{
    int radix;
    scheme_status s = scheme__expect(vm, scheme_is_number(args[0]), 0);
    if (s == SCHEME_OK)
        s = radix_of(vm, args, argc, &radix);
    if (s != SCHEME_OK)
        return s;
    char *text;
    size_t len;
    s = scheme_number_to_ascii(scheme__vm_gc(vm), args[0], radix, &text,
                               &len);
    if (s != SCHEME_OK)
        return s;
    if (!scheme_make_string_utf8(scheme__vm_gc(vm), (const uint8_t *)text,
                                 len, result))
        s = SCHEME_ERROR_OUT_OF_MEMORY;
    free(text);
    return s;
}

PRIMITIVE(p_string_to_number)
{
    int radix;
    scheme_status s = scheme__expect(vm, scheme_is_string(args[0]), 0);
    if (s == SCHEME_OK)
        s = radix_of(vm, args, argc, &radix);
    if (s != SCHEME_OK)
        return s;
    size_t len = scheme_string_utf8_length(args[0]);
    uint8_t *text = malloc(len + 1);
    if (text == NULL)
        return SCHEME_ERROR_OUT_OF_MEMORY;
    scheme_string_to_utf8(args[0], text);
    s = scheme_number_from_utf8(scheme__vm_gc(vm), text, len, radix, result);
    free(text);
    return s;
}

#define ANY SCHEME_ANY_ARGS

const scheme__builtin scheme__number_builtins[] = {
    { "+", p_add, 0, ANY },
    { "*", p_multiply, 0, ANY },
    { "-", p_subtract, 1, ANY },
    { "/", p_divide, 1, ANY },
    { "=", p_number_eq, 1, ANY },
    { "<", p_less, 1, ANY },
    { ">", p_greater, 1, ANY },
    { "<=", p_less_equal, 1, ANY },
    { ">=", p_greater_equal, 1, ANY },
    { "max", p_max, 1, ANY },
    { "min", p_min, 1, ANY },
    { "number?", p_number_p, 1, 1 },
    { "complex?", p_number_p, 1, 1 },
    { "real?", p_real_p, 1, 1 },
    { "rational?", p_rational_p, 1, 1 },
    { "integer?", p_integer_p, 1, 1 },
    { "exact?", p_exact_p, 1, 1 },
    { "inexact?", p_inexact_p, 1, 1 },
    { "exact-integer?", p_exact_integer_p, 1, 1 },
    { "nan?", p_nan_p, 1, 1 },
    { "infinite?", p_infinite_p, 1, 1 },
    { "finite?", p_finite_p, 1, 1 },
    { "zero?", p_zero_p, 1, 1 },
    { "positive?", p_positive_p, 1, 1 },
    { "negative?", p_negative_p, 1, 1 },
    { "odd?", p_odd_p, 1, 1 },
    { "even?", p_even_p, 1, 1 },
    { "abs", p_abs, 1, 1 },
    { "floor/", p_floor_divide, 2, 2 },
    { "floor-quotient", p_floor_quotient, 2, 2 },
    { "floor-remainder", p_floor_remainder, 2, 2 },
    { "truncate/", p_truncate_divide, 2, 2 },
    { "truncate-quotient", p_truncate_quotient, 2, 2 },
    { "truncate-remainder", p_truncate_remainder, 2, 2 },
    { "quotient", p_truncate_quotient, 2, 2 },
    { "remainder", p_truncate_remainder, 2, 2 },
    { "modulo", p_floor_remainder, 2, 2 },
    { "gcd", p_gcd, 0, ANY },
    { "lcm", p_lcm, 0, ANY },
    { "numerator", p_numerator, 1, 1 },
    { "denominator", p_denominator, 1, 1 },
    { "floor", p_floor, 1, 1 },
    { "ceiling", p_ceiling, 1, 1 },
    { "truncate", p_truncate, 1, 1 },
    { "round", p_round, 1, 1 },
    { "rationalize", p_rationalize, 2, 2 },
    { "exp", p_exp, 1, 1 },
    { "log", p_log, 1, 2 },
    { "sin", p_sin, 1, 1 },
    { "cos", p_cos, 1, 1 },
    { "tan", p_tan, 1, 1 },
    { "asin", p_asin, 1, 1 },
    { "acos", p_acos, 1, 1 },
    { "atan", p_atan, 1, 2 },
    { "square", p_square, 1, 1 },
    { "sqrt", p_sqrt, 1, 1 },
    { "exact-integer-sqrt", p_exact_integer_sqrt, 1, 1 },
    { "expt", p_expt, 2, 2 },
    { "make-rectangular", p_make_rectangular, 2, 2 },
    { "make-polar", p_make_polar, 2, 2 },
    { "real-part", p_real_part, 1, 1 },
    { "imag-part", p_imag_part, 1, 1 },
    { "magnitude", p_magnitude, 1, 1 },
    { "angle", p_angle, 1, 1 },
    { "exact", p_exact, 1, 1 },
    { "inexact", p_inexact, 1, 1 },
    { "exact->inexact", p_inexact, 1, 1 },
    { "inexact->exact", p_exact, 1, 1 },
    { "number->string", p_number_to_string, 1, 2 },
    { "string->number", p_string_to_number, 1, 2 },
};

const size_t scheme__number_builtin_count =
    sizeof(scheme__number_builtins) / sizeof(*scheme__number_builtins);
