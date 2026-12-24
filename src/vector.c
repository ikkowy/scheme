#include "vector.h"

#include <stdint.h>

bool scheme_make_vector(scheme_gc *gc, size_t length, scheme_value fill,
                        scheme_value *out)
{
    if (length > (SIZE_MAX - sizeof(scheme__vector)) / sizeof(scheme_value))
        return false;
    SCHEME_GC_PROTECT(gc, fill);
    scheme__vector *v = (scheme__vector *)scheme_gc_allocate(
        gc, SCHEME_TYPE_VECTOR,
        sizeof(*v) + length * sizeof(scheme_value));
    SCHEME_GC_UNPROTECT(gc, fill);
    if (v == NULL)
        return false;
    v->length = length;
    for (size_t k = 0; k < length; k++)
        v->elements[k] = fill;
    *out = scheme__value_of(&v->header);
    return true;
}
