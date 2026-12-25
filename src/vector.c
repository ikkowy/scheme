#include "vector.h"

#include <stdint.h>

static bool make(scheme_gc *gc, size_t length, scheme_value fill, bool pinned,
                 scheme_value *out) {
  if (length > (SIZE_MAX - sizeof(scheme__vector)) / sizeof(scheme_value))
    return false;
  size_t size = sizeof(scheme__vector) + length * sizeof(scheme_value);
  SCHEME_GC_PROTECT(gc, fill);
  scheme__vector *v =
      (scheme__vector *)(pinned ? scheme__gc_allocate_pinned(
                                      gc, SCHEME_TYPE_VECTOR, size)
                                : scheme_gc_allocate(gc, SCHEME_TYPE_VECTOR,
                                                     size));
  SCHEME_GC_UNPROTECT(gc, fill);
  if (v == NULL)
    return false;
  v->length = length;
  for (size_t k = 0; k < length; k++)
    v->elements[k] = fill;
  *out = scheme__value_of(&v->header);
  return true;
}

bool scheme_make_vector(scheme_gc *gc, size_t length, scheme_value fill,
                        scheme_value *out) {
  return make(gc, length, fill, false, out);
}

bool scheme__make_pinned_vector(scheme_gc *gc, size_t length, scheme_value fill,
                                scheme_value *out) {
  return make(gc, length, fill, true, out);
}
