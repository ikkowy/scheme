/*
 * Scheme vectors: fixed-length sequences of values.
 */

#ifndef SCHEME_VECTOR_H
#define SCHEME_VECTOR_H

#include "gc.h"

#include <stddef.h>

typedef struct {
  scheme__object header;
  size_t length;
  scheme_value elements[];
} scheme__vector;

/**
 * Allocates a vector with every element set to fill.
 *
 * @return false if memory is exhausted; *out is then unchanged.
 */
bool scheme_make_vector(scheme_gc *gc, size_t length, scheme_value fill,
                        scheme_value *out);

/** Like scheme_make_vector(), but the vector never moves. */
bool scheme__make_pinned_vector(scheme_gc *gc, size_t length, scheme_value fill,
                                scheme_value *out);

static inline bool scheme_is_vector(scheme_value v) {
  return scheme__is_object(v) &&
         scheme__object_of(v)->type == SCHEME_TYPE_VECTOR;
}

static inline scheme__vector *scheme__vector_of(scheme_value v) {
  assert(scheme_is_vector(v));
  return (scheme__vector *)scheme__object_of(v);
}

static inline size_t scheme_vector_length(scheme_value vector) {
  return scheme__vector_of(vector)->length;
}

/** k must be less than the length. */
static inline scheme_value scheme_vector_ref(scheme_value vector, size_t k) {
  assert(k < scheme_vector_length(vector));
  return scheme__vector_of(vector)->elements[k];
}

/** k must be less than the length. The vector must not be immutable. */
static inline void scheme_vector_set(scheme_gc *gc, scheme_value vector,
                                     size_t k, scheme_value v) {
  assert(!scheme_is_immutable(vector));
  assert(k < scheme_vector_length(vector));
  scheme__vector_of(vector)->elements[k] = v;
  scheme__gc_write_barrier(gc, scheme__object_of(vector), v);
}

#endif
