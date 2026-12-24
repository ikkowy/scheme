/* Vectors and bytevectors. */

#include "builtins.h"

#include "bytevector.h"
#include "str.h"
#include "vector.h"

#include <stdlib.h>
#include <string.h>

#define PRIMITIVE(name)                                                    \
    static scheme_status name(scheme_vm *vm, scheme_value *args,           \
                              size_t argc, scheme_value *result)

static scheme_status out_of_memory_unless(bool ok)
{
    return ok ? SCHEME_OK : SCHEME_ERROR_OUT_OF_MEMORY;
}

PRIMITIVE(p_vector_p)
{
    *result = scheme_make_boolean(scheme_is_vector(args[0]));
    return SCHEME_OK;
}

PRIMITIVE(p_make_vector)
{
    size_t n;
    scheme_status s = scheme__index(vm, args, 0, SIZE_MAX, &n);
    if (s != SCHEME_OK)
        return s;
    scheme_value fill = argc > 1 ? args[1] : scheme_unspecified();
    return out_of_memory_unless(
        scheme_make_vector(scheme__vm_gc(vm), n, fill, result));
}

/* A vector of count values, which stay reachable during the allocation. */
static scheme_status vector_of(scheme_vm *vm, const scheme_value *values,
                               size_t count, scheme_value *result)
{
    scheme_value v;
    if (!scheme_make_vector(scheme__vm_gc(vm), count, scheme_false(), &v))
        return SCHEME_ERROR_OUT_OF_MEMORY;
    for (size_t k = 0; k < count; k++)
        scheme_vector_set(scheme__vm_gc(vm), v, k, values[k]);
    *result = v;
    return SCHEME_OK;
}

PRIMITIVE(p_vector)
{
    return vector_of(vm, args, argc, result);
}

PRIMITIVE(p_vector_length)
{
    scheme_status s = scheme__expect(vm, scheme_is_vector(args[0]), 0);
    if (s == SCHEME_OK)
        *result = scheme_make_fixnum(
            (intptr_t)scheme_vector_length(args[0]));
    return s;
}

PRIMITIVE(p_vector_ref)
{
    size_t k;
    scheme_status s = scheme__expect(vm, scheme_is_vector(args[0]), 0);
    if (s == SCHEME_OK)
        s = scheme__element(vm, args, 1, scheme_vector_length(args[0]), &k);
    if (s == SCHEME_OK)
        *result = scheme_vector_ref(args[0], k);
    return s;
}

PRIMITIVE(p_vector_set)
{
    size_t k;
    scheme_status s = scheme__expect(vm, scheme_is_vector(args[0]), 0);
    if (s == SCHEME_OK)
        s = scheme__mutable(vm, args[0], 0);
    if (s == SCHEME_OK)
        s = scheme__element(vm, args, 1, scheme_vector_length(args[0]), &k);
    if (s == SCHEME_OK)
        scheme_vector_set(scheme__vm_gc(vm), args[0], k, args[2]);
    return s;
}

PRIMITIVE(p_vector_to_list)
{
    size_t start, end;
    scheme_status s = scheme__expect(vm, scheme_is_vector(args[0]), 0);
    if (s == SCHEME_OK)
        s = scheme__range(vm, args, argc, 1, scheme_vector_length(args[0]),
                          &start, &end);
    if (s != SCHEME_OK)
        return s;
    return out_of_memory_unless(scheme__list_from(
        scheme__vm_gc(vm), &scheme__vector_of(args[0])->elements[start],
        end - start, result));
}

PRIMITIVE(p_list_to_vector)
{
    size_t n;
    if (!scheme__list_length(args[0], &n))
        return scheme__vm_bad_argument(vm, 0, SCHEME_ERROR_WRONG_TYPE);
    scheme_value v;
    if (!scheme_make_vector(scheme__vm_gc(vm), n, scheme_false(), &v))
        return SCHEME_ERROR_OUT_OF_MEMORY;
    size_t k = 0;
    for (scheme_value l = args[0]; scheme_is_pair(l); l = scheme_cdr(l))
        scheme_vector_set(scheme__vm_gc(vm), v, k++, scheme_car(l));
    *result = v;
    return SCHEME_OK;
}

PRIMITIVE(p_vector_to_string)
{
    size_t start, end;
    scheme_status s = scheme__expect(vm, scheme_is_vector(args[0]), 0);
    if (s == SCHEME_OK)
        s = scheme__range(vm, args, argc, 1, scheme_vector_length(args[0]),
                          &start, &end);
    if (s != SCHEME_OK)
        return s;
    size_t n = end - start;
    unicode_codepoint *cps = malloc((n > 0 ? n : 1) * sizeof(*cps));
    if (cps == NULL)
        return SCHEME_ERROR_OUT_OF_MEMORY;
    for (size_t k = 0; k < n && s == SCHEME_OK; k++) {
        scheme_value c = scheme_vector_ref(args[0], start + k);
        if (scheme_is_char(c))
            cps[k] = scheme_char_value(c);
        else
            s = scheme__vm_bad_argument(vm, 0, SCHEME_ERROR_WRONG_TYPE);
    }
    if (s == SCHEME_OK)
        s = out_of_memory_unless(scheme_make_string_codepoints(
            scheme__vm_gc(vm), cps, n, result));
    free(cps);
    return s;
}

PRIMITIVE(p_string_to_vector)
{
    size_t start, end;
    scheme_status s = scheme__expect(vm, scheme_is_string(args[0]), 0);
    if (s == SCHEME_OK)
        s = scheme__range(vm, args, argc, 1, scheme_string_length(args[0]),
                          &start, &end);
    if (s != SCHEME_OK)
        return s;
    scheme_value v;
    if (!scheme_make_vector(scheme__vm_gc(vm), end - start, scheme_false(),
                            &v))
        return SCHEME_ERROR_OUT_OF_MEMORY;
    for (size_t k = start; k < end; k++)
        scheme_vector_set(scheme__vm_gc(vm), 
            v, k - start, scheme_make_char(scheme_string_ref(args[0], k)));
    *result = v;
    return SCHEME_OK;
}

PRIMITIVE(p_vector_copy)
{
    size_t start, end;
    scheme_status s = scheme__expect(vm, scheme_is_vector(args[0]), 0);
    if (s == SCHEME_OK)
        s = scheme__range(vm, args, argc, 1, scheme_vector_length(args[0]),
                          &start, &end);
    if (s != SCHEME_OK)
        return s;
    return vector_of(vm, &scheme__vector_of(args[0])->elements[start],
                     end - start, result);
}

PRIMITIVE(p_vector_copy_x)
{
    size_t at, start, end;
    scheme_status s = scheme__expect(vm, scheme_is_vector(args[0]), 0);
    if (s == SCHEME_OK)
        s = scheme__mutable(vm, args[0], 0);
    if (s == SCHEME_OK)
        s = scheme__index(vm, args, 1, scheme_vector_length(args[0]), &at);
    if (s == SCHEME_OK)
        s = scheme__expect(vm, scheme_is_vector(args[2]), 2);
    if (s == SCHEME_OK)
        s = scheme__range(vm, args, argc, 3, scheme_vector_length(args[2]),
                          &start, &end);
    if (s == SCHEME_OK && end - start > scheme_vector_length(args[0]) - at)
        s = scheme__vm_bad_argument(vm, 1, SCHEME_ERROR_OUT_OF_RANGE);
    if (s == SCHEME_OK && end > start) {
        scheme_value *to = &scheme__vector_of(args[0])->elements[at];
        memmove(to, &scheme__vector_of(args[2])->elements[start],
                (end - start) * sizeof(scheme_value));
        for (size_t k = 0; k < end - start; k++)
            scheme__gc_write_barrier(scheme__vm_gc(vm),
                                     scheme__object_of(args[0]), to[k]);
    }
    return s;
}

PRIMITIVE(p_vector_append)
{
    size_t total = 0;
    for (size_t k = 0; k < argc; k++) {
        if (!scheme_is_vector(args[k]))
            return scheme__vm_bad_argument(vm, k, SCHEME_ERROR_WRONG_TYPE);
        total += scheme_vector_length(args[k]);
    }
    scheme_value v;
    if (!scheme_make_vector(scheme__vm_gc(vm), total, scheme_false(), &v))
        return SCHEME_ERROR_OUT_OF_MEMORY;
    size_t i = 0;
    for (size_t k = 0; k < argc; k++) {
        for (size_t j = 0; j < scheme_vector_length(args[k]); j++)
            scheme_vector_set(scheme__vm_gc(vm), v, i++,
                              scheme_vector_ref(args[k], j));
    }
    *result = v;
    return SCHEME_OK;
}

PRIMITIVE(p_vector_fill)
{
    size_t start, end;
    scheme_status s = scheme__expect(vm, scheme_is_vector(args[0]), 0);
    if (s == SCHEME_OK)
        s = scheme__mutable(vm, args[0], 0);
    if (s == SCHEME_OK)
        s = scheme__range(vm, args, argc, 2, scheme_vector_length(args[0]),
                          &start, &end);
    if (s != SCHEME_OK)
        return s;
    for (size_t k = start; k < end; k++)
        scheme_vector_set(scheme__vm_gc(vm), args[0], k, args[1]);
    return SCHEME_OK;
}

PRIMITIVE(p_bytevector_p)
{
    *result = scheme_make_boolean(scheme_is_bytevector(args[0]));
    return SCHEME_OK;
}

static scheme_status byte_of(scheme_vm *vm, const scheme_value *args,
                             size_t index, uint8_t *out)
{
    size_t b;
    scheme_status s = scheme__index(vm, args, index, 255, &b);
    if (s == SCHEME_OK)
        *out = (uint8_t)b;
    return s;
}

PRIMITIVE(p_make_bytevector)
{
    size_t n;
    uint8_t fill = 0;
    scheme_status s = scheme__index(vm, args, 0, SIZE_MAX, &n);
    if (s == SCHEME_OK && argc > 1)
        s = byte_of(vm, args, 1, &fill);
    if (s != SCHEME_OK)
        return s;
    return out_of_memory_unless(
        scheme_make_bytevector(scheme__vm_gc(vm), n, fill, result));
}

PRIMITIVE(p_bytevector)
{
    uint8_t b;
    for (size_t k = 0; k < argc; k++) {
        scheme_status s = byte_of(vm, args, k, &b);
        if (s != SCHEME_OK)
            return s;
    }
    scheme_value bv;
    if (!scheme_make_bytevector(scheme__vm_gc(vm), argc, 0, &bv))
        return SCHEME_ERROR_OUT_OF_MEMORY;
    for (size_t k = 0; k < argc; k++)
        scheme_bytevector_u8_set(bv, k,
                                 (uint8_t)scheme_fixnum_value(args[k]));
    *result = bv;
    return SCHEME_OK;
}

PRIMITIVE(p_bytevector_length)
{
    scheme_status s = scheme__expect(vm, scheme_is_bytevector(args[0]), 0);
    if (s == SCHEME_OK)
        *result = scheme_make_fixnum(
            (intptr_t)scheme_bytevector_length(args[0]));
    return s;
}

PRIMITIVE(p_bytevector_u8_ref)
{
    size_t k;
    scheme_status s = scheme__expect(vm, scheme_is_bytevector(args[0]), 0);
    if (s == SCHEME_OK)
        s = scheme__element(vm, args, 1, scheme_bytevector_length(args[0]), &k);
    if (s == SCHEME_OK)
        *result = scheme_make_fixnum(scheme_bytevector_u8_ref(args[0], k));
    return s;
}

PRIMITIVE(p_bytevector_u8_set)
{
    size_t k;
    uint8_t b;
    scheme_status s = scheme__expect(vm, scheme_is_bytevector(args[0]), 0);
    if (s == SCHEME_OK)
        s = scheme__mutable(vm, args[0], 0);
    if (s == SCHEME_OK)
        s = scheme__element(vm, args, 1, scheme_bytevector_length(args[0]), &k);
    if (s == SCHEME_OK)
        s = byte_of(vm, args, 2, &b);
    if (s == SCHEME_OK)
        scheme_bytevector_u8_set(args[0], k, b);
    return s;
}

/* A new bytevector of bytes [start, end) of the given ones. */
static scheme_status bytes_of(scheme_vm *vm, scheme_value from, size_t start,
                              size_t end, scheme_value *result)
{
    scheme_gc *gc = scheme__vm_gc(vm);
    SCHEME_GC_PROTECT(gc, from);
    scheme_value bv;
    bool ok = scheme_make_bytevector(gc, end - start, 0, &bv);
    SCHEME_GC_UNPROTECT(gc, from);
    if (!ok)
        return SCHEME_ERROR_OUT_OF_MEMORY;
    if (end > start)
        memcpy(scheme__bytevector_of(bv)->bytes,
               scheme__bytevector_of(from)->bytes + start, end - start);
    *result = bv;
    return SCHEME_OK;
}

PRIMITIVE(p_bytevector_copy)
{
    size_t start, end;
    scheme_status s = scheme__expect(vm, scheme_is_bytevector(args[0]), 0);
    if (s == SCHEME_OK)
        s = scheme__range(vm, args, argc, 1,
                          scheme_bytevector_length(args[0]), &start, &end);
    return s != SCHEME_OK ? s : bytes_of(vm, args[0], start, end, result);
}

PRIMITIVE(p_bytevector_copy_x)
{
    size_t at, start, end;
    scheme_status s = scheme__expect(vm, scheme_is_bytevector(args[0]), 0);
    if (s == SCHEME_OK)
        s = scheme__mutable(vm, args[0], 0);
    if (s == SCHEME_OK)
        s = scheme__index(vm, args, 1, scheme_bytevector_length(args[0]),
                          &at);
    if (s == SCHEME_OK)
        s = scheme__expect(vm, scheme_is_bytevector(args[2]), 2);
    if (s == SCHEME_OK)
        s = scheme__range(vm, args, argc, 3,
                          scheme_bytevector_length(args[2]), &start, &end);
    if (s == SCHEME_OK
        && end - start > scheme_bytevector_length(args[0]) - at)
        s = scheme__vm_bad_argument(vm, 1, SCHEME_ERROR_OUT_OF_RANGE);
    if (s == SCHEME_OK && end > start)
        memmove(scheme__bytevector_of(args[0])->bytes + at,
                scheme__bytevector_of(args[2])->bytes + start, end - start);
    return s;
}

PRIMITIVE(p_bytevector_append)
{
    size_t total = 0;
    for (size_t k = 0; k < argc; k++) {
        if (!scheme_is_bytevector(args[k]))
            return scheme__vm_bad_argument(vm, k, SCHEME_ERROR_WRONG_TYPE);
        total += scheme_bytevector_length(args[k]);
    }
    scheme_value bv;
    if (!scheme_make_bytevector(scheme__vm_gc(vm), total, 0, &bv))
        return SCHEME_ERROR_OUT_OF_MEMORY;
    size_t i = 0;
    for (size_t k = 0; k < argc; k++) {
        size_t n = scheme_bytevector_length(args[k]);
        if (n > 0)
            memcpy(scheme__bytevector_of(bv)->bytes + i,
                   scheme__bytevector_of(args[k])->bytes, n);
        i += n;
    }
    *result = bv;
    return SCHEME_OK;
}

#define ANY SCHEME_ANY_ARGS

const scheme__builtin scheme__vector_builtins[] = {
    { "vector?", p_vector_p, 1, 1 },
    { "make-vector", p_make_vector, 1, 2 },
    { "vector", p_vector, 0, ANY },
    { "vector-length", p_vector_length, 1, 1 },
    { "vector-ref", p_vector_ref, 2, 2 },
    { "vector-set!", p_vector_set, 3, 3 },
    { "vector->list", p_vector_to_list, 1, 3 },
    { "list->vector", p_list_to_vector, 1, 1 },
    { "vector->string", p_vector_to_string, 1, 3 },
    { "string->vector", p_string_to_vector, 1, 3 },
    { "vector-copy", p_vector_copy, 1, 3 },
    { "vector-copy!", p_vector_copy_x, 3, 5 },
    { "vector-append", p_vector_append, 0, ANY },
    { "vector-fill!", p_vector_fill, 2, 4 },
    { "bytevector?", p_bytevector_p, 1, 1 },
    { "make-bytevector", p_make_bytevector, 1, 2 },
    { "bytevector", p_bytevector, 0, ANY },
    { "bytevector-length", p_bytevector_length, 1, 1 },
    { "bytevector-u8-ref", p_bytevector_u8_ref, 2, 2 },
    { "bytevector-u8-set!", p_bytevector_u8_set, 3, 3 },
    { "bytevector-copy", p_bytevector_copy, 1, 3 },
    { "bytevector-copy!", p_bytevector_copy_x, 3, 5 },
    { "bytevector-append", p_bytevector_append, 0, ANY },
};

const size_t scheme__vector_builtin_count =
    sizeof(scheme__vector_builtins) / sizeof(*scheme__vector_builtins);
