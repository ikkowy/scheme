/* Records, the parts that define-record-type is built from. */

#include "builtins.h"

#include "record.h"
#include "symbol.h"
#include "vector.h"

#define PRIMITIVE(name)                                                    \
    static scheme_status name(scheme_vm *vm, scheme_value *args,           \
                              size_t argc, scheme_value *result)

/* (%make-record-type name (field ...)) */
PRIMITIVE(p_make_record_type)
{
    size_t n;
    scheme_status s = scheme__expect(vm, scheme_is_symbol(args[0]), 0);
    if (s == SCHEME_OK)
        s = scheme__expect(vm, scheme__list_length(args[1], &n), 1);
    for (scheme_value l = args[1]; s == SCHEME_OK && scheme_is_pair(l);
         l = scheme_cdr(l))
        s = scheme__expect(vm, scheme_is_symbol(scheme_car(l)), 1);
    if (s != SCHEME_OK)
        return s;
    scheme_gc *gc = scheme__vm_gc(vm);
    scheme_value fields;
    if (!scheme_make_vector(gc, n, scheme_false(), &fields))
        return SCHEME_ERROR_OUT_OF_MEMORY;
    scheme_value l = args[1];
    for (size_t k = 0; k < n; k++, l = scheme_cdr(l))
        scheme_vector_set(scheme__vm_gc(vm), fields, k, scheme_car(l));
    return scheme_make_record_type(gc, args[0], fields, result)
               ? SCHEME_OK
               : SCHEME_ERROR_OUT_OF_MEMORY;
}

/* (%record-field-index type field) */
PRIMITIVE(p_record_field_index)
{
    scheme_status s = scheme__expect(vm, scheme_is_record_type(args[0]), 0);
    if (s != SCHEME_OK)
        return s;
    scheme_value fields = scheme__record_type_of(args[0])->fields;
    for (size_t k = 0; k < scheme_vector_length(fields); k++) {
        if (scheme_is_eq(scheme_vector_ref(fields, k), args[1])) {
            *result = scheme_make_fixnum((intptr_t)k);
            return SCHEME_OK;
        }
    }
    return scheme__vm_bad_argument(vm, 1, SCHEME_ERROR_OUT_OF_RANGE);
}

PRIMITIVE(p_make_record)
{
    scheme_status s = scheme__expect(vm, scheme_is_record_type(args[0]), 0);
    if (s != SCHEME_OK)
        return s;
    return scheme_make_record(scheme__vm_gc(vm), args[0], result)
               ? SCHEME_OK
               : SCHEME_ERROR_OUT_OF_MEMORY;
}

/* (%record? obj type) */
PRIMITIVE(p_record_p)
{
    *result = scheme_make_boolean(
        scheme_is_record(args[0])
        && scheme_is_eq(scheme__record_of(args[0])->type, args[1]));
    return SCHEME_OK;
}

static scheme_status field_of(scheme_vm *vm, scheme_value *args,
                              size_t *index)
{
    scheme_status s = scheme__expect(vm, scheme_is_record(args[0]), 0);
    if (s != SCHEME_OK)
        return s;
    return scheme__element(vm, args, 1, scheme__record_of(args[0])->count,
                           index);
}

/* (%record-ref record index) */
PRIMITIVE(p_record_ref)
{
    size_t k;
    scheme_status s = field_of(vm, args, &k);
    if (s == SCHEME_OK)
        *result = scheme__record_of(args[0])->fields[k];
    return s;
}

/* (%record-set! record index value) */
PRIMITIVE(p_record_set)
{
    size_t k;
    scheme_status s = field_of(vm, args, &k);
    if (s == SCHEME_OK) {
        scheme__record_of(args[0])->fields[k] = args[2];
        scheme__gc_write_barrier(scheme__vm_gc(vm), scheme__object_of(args[0]),
                                 args[2]);
        *result = scheme_unspecified();
    }
    return s;
}

const scheme__builtin scheme__record_builtins[] = {
    { "%make-record-type", p_make_record_type, 2, 2 },
    { "%record-field-index", p_record_field_index, 2, 2 },
    { "%make-record", p_make_record, 1, 1 },
    { "%record?", p_record_p, 2, 2 },
    { "%record-ref", p_record_ref, 2, 2 },
    { "%record-set!", p_record_set, 3, 3 },
};

const size_t scheme__record_builtin_count =
    sizeof(scheme__record_builtins) / sizeof(scheme__record_builtins[0]);
