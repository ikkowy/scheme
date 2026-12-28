#include "error_object.h"

bool scheme_make_error_object(scheme_gc *gc, scheme_error_kind kind,
                              scheme_value message, scheme_value irritants,
                              scheme_lexer_position position, scheme_value file,
                              scheme_value *out) {
  SCHEME_GC_PROTECT(gc, message);
  SCHEME_GC_PROTECT(gc, irritants);
  SCHEME_GC_PROTECT(gc, file);
  scheme__error_object *e = (scheme__error_object *)scheme_gc_allocate(
      gc, SCHEME_TYPE_ERROR_OBJECT, sizeof(*e));
  SCHEME_GC_UNPROTECT(gc, file);
  SCHEME_GC_UNPROTECT(gc, irritants);
  SCHEME_GC_UNPROTECT(gc, message);
  if (e == NULL)
    return false;
  e->kind = (uint8_t)kind;
  e->message = message;
  e->irritants = irritants;
  e->position = position;
  e->file = file;
  e->tag = scheme_false();
  *out = scheme__value_of(&e->header);
  return true;
}
