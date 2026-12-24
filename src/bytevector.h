/*
 * Scheme bytevectors: fixed-length sequences of bytes.
 */

#ifndef SCHEME_BYTEVECTOR_H
#define SCHEME_BYTEVECTOR_H

#include "gc.h"

#include <stddef.h>
#include <stdint.h>

typedef struct {
    scheme__object header;
    size_t length;
    uint8_t bytes[];
} scheme__bytevector;

/**
 * Allocates a bytevector with every byte set to fill.
 *
 * @return false if memory is exhausted; *out is then unchanged.
 */
bool scheme_make_bytevector(scheme_gc *gc, size_t length, uint8_t fill,
                            scheme_value *out);

static inline bool scheme_is_bytevector(scheme_value v)
{
    return scheme__is_object(v)
           && scheme__object_of(v)->type == SCHEME_TYPE_BYTEVECTOR;
}

static inline scheme__bytevector *scheme__bytevector_of(scheme_value v)
{
    assert(scheme_is_bytevector(v));
    return (scheme__bytevector *)scheme__object_of(v);
}

static inline size_t scheme_bytevector_length(scheme_value bytevector)
{
    return scheme__bytevector_of(bytevector)->length;
}

/** k must be less than the length. */
static inline uint8_t scheme_bytevector_u8_ref(scheme_value bytevector,
                                               size_t k)
{
    assert(k < scheme_bytevector_length(bytevector));
    return scheme__bytevector_of(bytevector)->bytes[k];
}

/** k must be less than the length. The bytevector must not be immutable. */
static inline void scheme_bytevector_u8_set(scheme_value bytevector,
                                            size_t k, uint8_t byte)
{
    assert(!scheme_is_immutable(bytevector));
    assert(k < scheme_bytevector_length(bytevector));
    scheme__bytevector_of(bytevector)->bytes[k] = byte;
}

#endif
