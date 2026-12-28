/*
 * Objects of the types that modules define, which hold Scheme values in
 * slots and native memory that never moves.
 */

#ifndef SCHEME_FOREIGN_H
#define SCHEME_FOREIGN_H

#include "gc.h"
#include "scheme_module.h"

/* An object of a type that a module defined. */
typedef struct {
  scheme__object header;
  const scheme_object_type *type;
  void *native; /* counted toward the heap; NULL if native_size is 0 */
  size_t native_size;
  size_t count;
  scheme_value slots[];
} scheme__foreign;

static inline bool scheme__is_foreign(scheme_value v) {
  return scheme__is_object(v) &&
         scheme__object_of(v)->type == SCHEME_TYPE_FOREIGN;
}

static inline scheme__foreign *scheme__foreign_of(scheme_value v) {
  assert(scheme__is_foreign(v));
  return (scheme__foreign *)scheme__object_of(v);
}

/** Releases the native memory of a dead object; for the collector. */
void scheme__foreign_finalize(scheme__foreign *f);

#endif
