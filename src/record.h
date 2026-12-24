/*
 * Records: objects of types that define-record-type introduces.
 */

#ifndef SCHEME_RECORD_H
#define SCHEME_RECORD_H

#include "gc.h"

typedef struct {
    scheme__object header;
    scheme_value name;          /* a symbol */
    scheme_value fields;        /* a vector of symbols */
} scheme__record_type;

typedef struct {
    scheme__object header;
    scheme_value type;
    size_t count;
    scheme_value fields[];
} scheme__record;

static inline bool scheme_is_record_type(scheme_value v)
{
    return scheme__is_object(v)
           && scheme__object_of(v)->type == SCHEME_TYPE_RECORD_TYPE;
}

static inline scheme__record_type *scheme__record_type_of(scheme_value v)
{
    assert(scheme_is_record_type(v));
    return (scheme__record_type *)scheme__object_of(v);
}

static inline bool scheme_is_record(scheme_value v)
{
    return scheme__is_object(v)
           && scheme__object_of(v)->type == SCHEME_TYPE_RECORD;
}

static inline scheme__record *scheme__record_of(scheme_value v)
{
    assert(scheme_is_record(v));
    return (scheme__record *)scheme__object_of(v);
}

/** @return false if memory is exhausted; *out is then unchanged. */
bool scheme_make_record_type(scheme_gc *gc, scheme_value name,
                             scheme_value fields, scheme_value *out);

/** A record whose fields are all #f. */
bool scheme_make_record(scheme_gc *gc, scheme_value type, scheme_value *out);

#endif
