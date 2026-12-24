#include "bytevector.h"

#include <string.h>

bool scheme_make_bytevector(scheme_gc *gc, size_t length, uint8_t fill,
                            scheme_value *out)
{
    if (length > SIZE_MAX - sizeof(scheme__bytevector))
        return false;
    scheme__bytevector *b = (scheme__bytevector *)scheme_gc_allocate(
        gc, SCHEME_TYPE_BYTEVECTOR, sizeof(*b) + length);
    if (b == NULL)
        return false;
    b->length = length;
    if (length > 0)
        memset(b->bytes, fill, length);
    *out = scheme__value_of(&b->header);
    return true;
}
