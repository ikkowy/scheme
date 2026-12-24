/* Characters and strings. */

#include "builtins.h"

#include "bytevector.h"
#include "str.h"

#include <stdlib.h>
#include <string.h>

#define PRIMITIVE(name)                                                    \
    static scheme_status name(scheme_vm *vm, scheme_value *args,           \
                              size_t argc, scheme_value *result)

static scheme_status out_of_memory_unless(bool ok)
{
    return ok ? SCHEME_OK : SCHEME_ERROR_OUT_OF_MEMORY;
}

PRIMITIVE(p_char_p)
{
    *result = scheme_make_boolean(scheme_is_char(args[0]));
    return SCHEME_OK;
}

PRIMITIVE(p_char_to_integer)
{
    scheme_status s = scheme__expect(vm, scheme_is_char(args[0]), 0);
    if (s == SCHEME_OK)
        *result = scheme_make_fixnum(scheme_char_value(args[0]));
    return s;
}

PRIMITIVE(p_integer_to_char)
{
    size_t n;
    scheme_status s = scheme__index(vm, args, 0, 0x10FFFF, &n);
    if (s == SCHEME_OK && !unicode_is_scalar((unicode_codepoint)n))
        s = scheme__vm_bad_argument(vm, 0, SCHEME_ERROR_OUT_OF_RANGE);
    if (s == SCHEME_OK)
        *result = scheme_make_char((unicode_codepoint)n);
    return s;
}

enum { LESS = 1, EQUAL = 2, GREATER = 4 };

static int order_of(long difference)
{
    return difference < 0 ? LESS : difference > 0 ? GREATER : EQUAL;
}

static scheme_status compare_chars(scheme_vm *vm, scheme_value *args,
                                   size_t argc, int accept, bool fold,
                                   scheme_value *result)
{
    for (size_t k = 0; k < argc; k++) {
        if (!scheme_is_char(args[k]))
            return scheme__vm_bad_argument(vm, k, SCHEME_ERROR_WRONG_TYPE);
    }
    bool holds = true;
    for (size_t k = 0; k + 1 < argc; k++) {
        unicode_codepoint a = scheme_char_value(args[k]);
        unicode_codepoint b = scheme_char_value(args[k + 1]);
        if (fold) {
            a = unicode_foldcase(a);
            b = unicode_foldcase(b);
        }
        if (!(order_of((long)a - (long)b) & accept))
            holds = false;
    }
    *result = scheme_make_boolean(holds);
    return SCHEME_OK;
}

#define COMPARE(name, compare, accept, fold)                               \
    PRIMITIVE(name)                                                        \
    {                                                                      \
        return compare(vm, args, argc, accept, fold, result);              \
    }

COMPARE(p_char_eq, compare_chars, EQUAL, false)
COMPARE(p_char_lt, compare_chars, LESS, false)
COMPARE(p_char_gt, compare_chars, GREATER, false)
COMPARE(p_char_le, compare_chars, LESS | EQUAL, false)
COMPARE(p_char_ge, compare_chars, GREATER | EQUAL, false)
COMPARE(p_char_ci_eq, compare_chars, EQUAL, true)
COMPARE(p_char_ci_lt, compare_chars, LESS, true)
COMPARE(p_char_ci_gt, compare_chars, GREATER, true)
COMPARE(p_char_ci_le, compare_chars, LESS | EQUAL, true)
COMPARE(p_char_ci_ge, compare_chars, GREATER | EQUAL, true)

static scheme_status char_test(scheme_vm *vm, scheme_value *args,
                               bool (*test)(unicode_codepoint),
                               scheme_value *result)
{
    scheme_status s = scheme__expect(vm, scheme_is_char(args[0]), 0);
    if (s == SCHEME_OK)
        *result = scheme_make_boolean(test(scheme_char_value(args[0])));
    return s;
}

static bool is_numeric(unicode_codepoint cp)
{
    return unicode_digit_value(cp) >= 0;
}

#define CHAR_TEST(name, test)                                              \
    PRIMITIVE(name)                                                        \
    {                                                                      \
        return char_test(vm, args, test, result);                          \
    }

CHAR_TEST(p_char_alphabetic_p, unicode_is_alphabetic)
CHAR_TEST(p_char_numeric_p, is_numeric)
CHAR_TEST(p_char_whitespace_p, unicode_is_white_space)
CHAR_TEST(p_char_upper_case_p, unicode_is_uppercase)
CHAR_TEST(p_char_lower_case_p, unicode_is_lowercase)

PRIMITIVE(p_digit_value)
{
    scheme_status s = scheme__expect(vm, scheme_is_char(args[0]), 0);
    if (s != SCHEME_OK)
        return s;
    int digit = unicode_digit_value(scheme_char_value(args[0]));
    *result = digit < 0 ? scheme_false() : scheme_make_fixnum(digit);
    return SCHEME_OK;
}

static scheme_status char_map(scheme_vm *vm, scheme_value *args,
                              unicode_codepoint (*map)(unicode_codepoint),
                              scheme_value *result)
{
    scheme_status s = scheme__expect(vm, scheme_is_char(args[0]), 0);
    if (s == SCHEME_OK)
        *result = scheme_make_char(map(scheme_char_value(args[0])));
    return s;
}

PRIMITIVE(p_char_upcase)
{
    return char_map(vm, args, unicode_upcase, result);
}

PRIMITIVE(p_char_downcase)
{
    return char_map(vm, args, unicode_downcase, result);
}

PRIMITIVE(p_char_foldcase)
{
    return char_map(vm, args, unicode_foldcase, result);
}

PRIMITIVE(p_string_p)
{
    *result = scheme_make_boolean(scheme_is_string(args[0]));
    return SCHEME_OK;
}

PRIMITIVE(p_make_string)
{
    size_t n;
    scheme_status s = scheme__index(vm, args, 0, SIZE_MAX, &n);
    if (s == SCHEME_OK && argc > 1)
        s = scheme__expect(vm, scheme_is_char(args[1]), 1);
    if (s != SCHEME_OK)
        return s;
    unicode_codepoint fill = argc > 1 ? scheme_char_value(args[1]) : ' ';
    return out_of_memory_unless(
        scheme_make_string(scheme__vm_gc(vm), n, fill, result));
}

/* A string of the characters in values[0..count). */
static scheme_status string_of_chars(scheme_vm *vm,
                                     const scheme_value *values,
                                     size_t count, scheme_value *result)
{
    unicode_codepoint *cps = malloc((count > 0 ? count : 1) * sizeof(*cps));
    if (cps == NULL)
        return SCHEME_ERROR_OUT_OF_MEMORY;
    for (size_t k = 0; k < count; k++)
        cps[k] = scheme_char_value(values[k]);
    scheme_status s = out_of_memory_unless(scheme_make_string_codepoints(
        scheme__vm_gc(vm), cps, count, result));
    free(cps);
    return s;
}

PRIMITIVE(p_string)
{
    for (size_t k = 0; k < argc; k++) {
        if (!scheme_is_char(args[k]))
            return scheme__vm_bad_argument(vm, k, SCHEME_ERROR_WRONG_TYPE);
    }
    return string_of_chars(vm, args, argc, result);
}

PRIMITIVE(p_string_length)
{
    scheme_status s = scheme__expect(vm, scheme_is_string(args[0]), 0);
    if (s == SCHEME_OK)
        *result = scheme_make_fixnum(
            (intptr_t)scheme_string_length(args[0]));
    return s;
}

PRIMITIVE(p_string_ref)
{
    size_t k;
    scheme_status s = scheme__expect(vm, scheme_is_string(args[0]), 0);
    if (s == SCHEME_OK)
        s = scheme__element(vm, args, 1, scheme_string_length(args[0]), &k);
    if (s == SCHEME_OK)
        *result = scheme_make_char(scheme_string_ref(args[0], k));
    return s;
}

PRIMITIVE(p_string_set)
{
    size_t k;
    scheme_status s = scheme__expect(vm, scheme_is_string(args[0]), 0);
    if (s == SCHEME_OK)
        s = scheme__mutable(vm, args[0], 0);
    if (s == SCHEME_OK)
        s = scheme__element(vm, args, 1, scheme_string_length(args[0]), &k);
    if (s == SCHEME_OK)
        s = scheme__expect(vm, scheme_is_char(args[2]), 2);
    if (s == SCHEME_OK)
        s = out_of_memory_unless(scheme_string_set(
            scheme__vm_gc(vm), args[0], k, scheme_char_value(args[2])));
    return s;
}

/* The UTF-8 of characters [start, end) of a string; *out is malloc'd. */
static scheme_status utf8_of(scheme_value s, size_t start, size_t end,
                             uint8_t **out, size_t *len)
{
    size_t n = 0;
    uint8_t buf[4];
    for (size_t k = start; k < end; k++)
        n += (size_t)unicode_encode_utf8(scheme_string_ref(s, k), buf);
    uint8_t *text = malloc(n > 0 ? n : 1);
    if (text == NULL)
        return SCHEME_ERROR_OUT_OF_MEMORY;
    size_t i = 0;
    for (size_t k = start; k < end; k++)
        i += (size_t)unicode_encode_utf8(scheme_string_ref(s, k), text + i);
    *out = text;
    *len = n;
    return SCHEME_OK;
}

/* UTF-8 orders strings by code point, as memcmp() compares it. */
static scheme_status compare_strings(scheme_vm *vm, scheme_value *args,
                                     size_t argc, int accept, bool fold,
                                     scheme_value *result)
{
    for (size_t k = 0; k < argc; k++) {
        if (!scheme_is_string(args[k]))
            return scheme__vm_bad_argument(vm, k, SCHEME_ERROR_WRONG_TYPE);
    }
    bool holds = true;
    uint8_t *prev = NULL;
    size_t prev_len = 0;
    scheme_status s = SCHEME_OK;
    for (size_t k = 0; k < argc && s == SCHEME_OK; k++) {
        uint8_t *text;
        size_t len;
        s = utf8_of(args[k], 0, scheme_string_length(args[k]), &text, &len);
        if (s != SCHEME_OK)
            break;
        if (fold) {
            uint8_t *folded = unicode_foldcase_utf8(text, len, &len);
            free(text);
            text = folded;
            if (text == NULL) {
                s = SCHEME_ERROR_OUT_OF_MEMORY;
                break;
            }
        }
        if (prev != NULL) {
            size_t n = prev_len < len ? prev_len : len;
            int c = n > 0 ? memcmp(prev, text, n) : 0;
            long d = c != 0 ? c : (long)prev_len - (long)len;
            if (!(order_of(d) & accept))
                holds = false;
        }
        free(prev);
        prev = text;
        prev_len = len;
    }
    free(prev);
    *result = scheme_make_boolean(holds);
    return s;
}

COMPARE(p_string_eq, compare_strings, EQUAL, false)
COMPARE(p_string_lt, compare_strings, LESS, false)
COMPARE(p_string_gt, compare_strings, GREATER, false)
COMPARE(p_string_le, compare_strings, LESS | EQUAL, false)
COMPARE(p_string_ge, compare_strings, GREATER | EQUAL, false)
COMPARE(p_string_ci_eq, compare_strings, EQUAL, true)
COMPARE(p_string_ci_lt, compare_strings, LESS, true)
COMPARE(p_string_ci_gt, compare_strings, GREATER, true)
COMPARE(p_string_ci_le, compare_strings, LESS | EQUAL, true)
COMPARE(p_string_ci_ge, compare_strings, GREATER | EQUAL, true)

typedef uint8_t *case_fn(const uint8_t *, size_t, size_t *);

static scheme_status string_case(scheme_vm *vm, scheme_value *args,
                                 case_fn *fn, scheme_value *result)
{
    scheme_status s = scheme__expect(vm, scheme_is_string(args[0]), 0);
    uint8_t *text;
    size_t len;
    if (s == SCHEME_OK)
        s = utf8_of(args[0], 0, scheme_string_length(args[0]), &text, &len);
    if (s != SCHEME_OK)
        return s;
    uint8_t *mapped = fn(text, len, &len);
    free(text);
    if (mapped == NULL)
        return SCHEME_ERROR_OUT_OF_MEMORY;
    s = out_of_memory_unless(
        scheme_make_string_utf8(scheme__vm_gc(vm), mapped, len, result));
    free(mapped);
    return s;
}

PRIMITIVE(p_string_upcase)
{
    return string_case(vm, args, unicode_upcase_utf8, result);
}

PRIMITIVE(p_string_downcase)
{
    return string_case(vm, args, unicode_downcase_utf8, result);
}

PRIMITIVE(p_string_foldcase)
{
    return string_case(vm, args, unicode_foldcase_utf8, result);
}

/* Characters [start, end) of a string as a new string. */
static scheme_status substring(scheme_vm *vm, scheme_value s, size_t start,
                               size_t end, scheme_value *result)
{
    size_t n = end - start;
    unicode_codepoint *cps = malloc((n > 0 ? n : 1) * sizeof(*cps));
    if (cps == NULL)
        return SCHEME_ERROR_OUT_OF_MEMORY;
    for (size_t k = 0; k < n; k++)
        cps[k] = scheme_string_ref(s, start + k);
    scheme_status st = out_of_memory_unless(
        scheme_make_string_codepoints(scheme__vm_gc(vm), cps, n, result));
    free(cps);
    return st;
}

PRIMITIVE(p_string_copy)
{
    size_t start, end;
    scheme_status s = scheme__expect(vm, scheme_is_string(args[0]), 0);
    if (s == SCHEME_OK)
        s = scheme__range(vm, args, argc, 1, scheme_string_length(args[0]),
                          &start, &end);
    return s != SCHEME_OK ? s : substring(vm, args[0], start, end, result);
}

PRIMITIVE(p_substring)
{
    return p_string_copy(vm, args, argc, result);
}

PRIMITIVE(p_string_append)
{
    size_t total = 0;
    for (size_t k = 0; k < argc; k++) {
        if (!scheme_is_string(args[k]))
            return scheme__vm_bad_argument(vm, k, SCHEME_ERROR_WRONG_TYPE);
        total += scheme_string_length(args[k]);
    }
    unicode_codepoint *cps = malloc((total > 0 ? total : 1) * sizeof(*cps));
    if (cps == NULL)
        return SCHEME_ERROR_OUT_OF_MEMORY;
    size_t i = 0;
    for (size_t k = 0; k < argc; k++) {
        for (size_t j = 0; j < scheme_string_length(args[k]); j++)
            cps[i++] = scheme_string_ref(args[k], j);
    }
    scheme_status s = out_of_memory_unless(scheme_make_string_codepoints(
        scheme__vm_gc(vm), cps, total, result));
    free(cps);
    return s;
}

PRIMITIVE(p_string_to_list)
{
    size_t start, end;
    scheme_status s = scheme__expect(vm, scheme_is_string(args[0]), 0);
    if (s == SCHEME_OK)
        s = scheme__range(vm, args, argc, 1, scheme_string_length(args[0]),
                          &start, &end);
    if (s != SCHEME_OK)
        return s;
    scheme_gc *gc = scheme__vm_gc(vm);
    scheme_value list = scheme_empty_list();
    SCHEME_GC_PROTECT(gc, list);
    for (size_t k = end; k-- > start && s == SCHEME_OK;) {
        scheme_value c = scheme_make_char(scheme_string_ref(args[0], k));
        s = out_of_memory_unless(scheme_make_pair(gc, c, list, &list));
    }
    SCHEME_GC_UNPROTECT(gc, list);
    *result = list;
    return s;
}

PRIMITIVE(p_list_to_string)
{
    size_t n;
    if (!scheme__list_length(args[0], &n))
        return scheme__vm_bad_argument(vm, 0, SCHEME_ERROR_WRONG_TYPE);
    unicode_codepoint *cps = malloc((n > 0 ? n : 1) * sizeof(*cps));
    if (cps == NULL)
        return SCHEME_ERROR_OUT_OF_MEMORY;
    size_t k = 0;
    scheme_status s = SCHEME_OK;
    for (scheme_value l = args[0]; scheme_is_pair(l); l = scheme_cdr(l)) {
        if (!scheme_is_char(scheme_car(l))) {
            s = scheme__vm_bad_argument(vm, 0, SCHEME_ERROR_WRONG_TYPE);
            break;
        }
        cps[k++] = scheme_char_value(scheme_car(l));
    }
    if (s == SCHEME_OK)
        s = out_of_memory_unless(scheme_make_string_codepoints(
            scheme__vm_gc(vm), cps, n, result));
    free(cps);
    return s;
}

PRIMITIVE(p_string_copy_x)
{
    size_t at, start, end;
    scheme_status s = scheme__expect(vm, scheme_is_string(args[0]), 0);
    if (s == SCHEME_OK)
        s = scheme__mutable(vm, args[0], 0);
    if (s == SCHEME_OK)
        s = scheme__index(vm, args, 1, scheme_string_length(args[0]), &at);
    if (s == SCHEME_OK)
        s = scheme__expect(vm, scheme_is_string(args[2]), 2);
    if (s == SCHEME_OK)
        s = scheme__range(vm, args, argc, 3, scheme_string_length(args[2]),
                          &start, &end);
    if (s == SCHEME_OK && end - start > scheme_string_length(args[0]) - at)
        s = scheme__vm_bad_argument(vm, 1, SCHEME_ERROR_OUT_OF_RANGE);
    if (s != SCHEME_OK)
        return s;
    /* A copy first, since the strings may be the same. */
    size_t n = end - start;
    unicode_codepoint *cps = malloc((n > 0 ? n : 1) * sizeof(*cps));
    if (cps == NULL)
        return SCHEME_ERROR_OUT_OF_MEMORY;
    for (size_t k = 0; k < n; k++)
        cps[k] = scheme_string_ref(args[2], start + k);
    for (size_t k = 0; k < n && s == SCHEME_OK; k++)
        s = out_of_memory_unless(
            scheme_string_set(scheme__vm_gc(vm), args[0], at + k, cps[k]));
    free(cps);
    return s;
}

PRIMITIVE(p_string_fill)
{
    size_t start, end;
    scheme_status s = scheme__expect(vm, scheme_is_string(args[0]), 0);
    if (s == SCHEME_OK)
        s = scheme__mutable(vm, args[0], 0);
    if (s == SCHEME_OK)
        s = scheme__expect(vm, scheme_is_char(args[1]), 1);
    if (s == SCHEME_OK)
        s = scheme__range(vm, args, argc, 2, scheme_string_length(args[0]),
                          &start, &end);
    if (s != SCHEME_OK)
        return s;
    for (size_t k = start; s == SCHEME_OK && k < end; k++)
        s = out_of_memory_unless(scheme_string_set(
            scheme__vm_gc(vm), args[0], k, scheme_char_value(args[1])));
    return s;
}

PRIMITIVE(p_string_to_utf8)
{
    size_t start, end;
    scheme_status s = scheme__expect(vm, scheme_is_string(args[0]), 0);
    if (s == SCHEME_OK)
        s = scheme__range(vm, args, argc, 1, scheme_string_length(args[0]),
                          &start, &end);
    uint8_t *text;
    size_t len;
    if (s == SCHEME_OK)
        s = utf8_of(args[0], start, end, &text, &len);
    if (s != SCHEME_OK)
        return s;
    scheme_value bv;
    if (scheme_make_bytevector(scheme__vm_gc(vm), len, 0, &bv)) {
        if (len > 0)
            memcpy(scheme__bytevector_of(bv)->bytes, text, len);
        *result = bv;
    } else {
        s = SCHEME_ERROR_OUT_OF_MEMORY;
    }
    free(text);
    return s;
}

PRIMITIVE(p_utf8_to_string)
{
    size_t start, end;
    scheme_status s = scheme__expect(vm, scheme_is_bytevector(args[0]), 0);
    if (s == SCHEME_OK)
        s = scheme__range(vm, args, argc, 1,
                          scheme_bytevector_length(args[0]), &start, &end);
    if (s != SCHEME_OK)
        return s;
    const uint8_t *bytes = scheme__bytevector_of(args[0])->bytes + start;
    if (!unicode_is_valid_utf8(bytes, end - start))
        return scheme__vm_fail(vm, SCHEME_ERROR_OUT_OF_RANGE,
                               "invalid UTF-8");
    /* The bytevector stays put while the string is allocated. */
    return out_of_memory_unless(scheme_make_string_utf8(
        scheme__vm_gc(vm), bytes, end - start, result));
}

#define ANY SCHEME_ANY_ARGS

const scheme__builtin scheme__text_builtins[] = {
    { "char?", p_char_p, 1, 1 },
    { "char->integer", p_char_to_integer, 1, 1 },
    { "integer->char", p_integer_to_char, 1, 1 },
    { "char=?", p_char_eq, 1, ANY },
    { "char<?", p_char_lt, 1, ANY },
    { "char>?", p_char_gt, 1, ANY },
    { "char<=?", p_char_le, 1, ANY },
    { "char>=?", p_char_ge, 1, ANY },
    { "char-ci=?", p_char_ci_eq, 1, ANY },
    { "char-ci<?", p_char_ci_lt, 1, ANY },
    { "char-ci>?", p_char_ci_gt, 1, ANY },
    { "char-ci<=?", p_char_ci_le, 1, ANY },
    { "char-ci>=?", p_char_ci_ge, 1, ANY },
    { "char-alphabetic?", p_char_alphabetic_p, 1, 1 },
    { "char-numeric?", p_char_numeric_p, 1, 1 },
    { "char-whitespace?", p_char_whitespace_p, 1, 1 },
    { "char-upper-case?", p_char_upper_case_p, 1, 1 },
    { "char-lower-case?", p_char_lower_case_p, 1, 1 },
    { "digit-value", p_digit_value, 1, 1 },
    { "char-upcase", p_char_upcase, 1, 1 },
    { "char-downcase", p_char_downcase, 1, 1 },
    { "char-foldcase", p_char_foldcase, 1, 1 },
    { "string?", p_string_p, 1, 1 },
    { "make-string", p_make_string, 1, 2 },
    { "string", p_string, 0, ANY },
    { "string-length", p_string_length, 1, 1 },
    { "string-ref", p_string_ref, 2, 2 },
    { "string-set!", p_string_set, 3, 3 },
    { "string=?", p_string_eq, 1, ANY },
    { "string<?", p_string_lt, 1, ANY },
    { "string>?", p_string_gt, 1, ANY },
    { "string<=?", p_string_le, 1, ANY },
    { "string>=?", p_string_ge, 1, ANY },
    { "string-ci=?", p_string_ci_eq, 1, ANY },
    { "string-ci<?", p_string_ci_lt, 1, ANY },
    { "string-ci>?", p_string_ci_gt, 1, ANY },
    { "string-ci<=?", p_string_ci_le, 1, ANY },
    { "string-ci>=?", p_string_ci_ge, 1, ANY },
    { "string-upcase", p_string_upcase, 1, 1 },
    { "string-downcase", p_string_downcase, 1, 1 },
    { "string-foldcase", p_string_foldcase, 1, 1 },
    { "substring", p_substring, 3, 3 },
    { "string-append", p_string_append, 0, ANY },
    { "string->list", p_string_to_list, 1, 3 },
    { "list->string", p_list_to_string, 1, 1 },
    { "string-copy", p_string_copy, 1, 3 },
    { "string-copy!", p_string_copy_x, 3, 5 },
    { "string-fill!", p_string_fill, 2, 4 },
    { "string->utf8", p_string_to_utf8, 1, 3 },
    { "utf8->string", p_utf8_to_string, 1, 3 },
};

const size_t scheme__text_builtin_count =
    sizeof(scheme__text_builtins) / sizeof(*scheme__text_builtins);
