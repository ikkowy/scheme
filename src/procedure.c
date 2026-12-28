#include "procedure.h"

#include "symbol.h"
#include "vector.h"

#include <stdlib.h>
#include <string.h>

bool scheme_make_primitive(scheme_gc *gc, scheme_primitive_fn *fn,
                           const char *name, size_t min_args, size_t max_args,
                           scheme_value *out) {
  scheme__primitive *p = (scheme__primitive *)scheme_gc_allocate(
      gc, SCHEME_TYPE_PRIMITIVE, sizeof(*p));
  if (p == NULL)
    return false;
  p->fn = fn;
  p->name = name;
  p->min_args = min_args;
  p->max_args = max_args;
  p->op = -1;
  p->data = NULL;
  p->state = scheme__unassigned();
  *out = scheme__value_of(&p->header);
  return true;
}

/* A copy of size bytes counted toward the heap; NULL if none or failed. */
static void *copy_counted(scheme_gc *gc, const void *src, size_t size) {
  if (size == 0)
    return NULL;
  void *copy = scheme__gc_malloc(gc, size);
  if (copy != NULL)
    memcpy(copy, src, size);
  return copy;
}

bool scheme__make_code(scheme_gc *gc, const scheme__code_template *t,
                       scheme_value *out) {
  scheme_value constants;
  /* Never moving, it lets the machine keep a pointer to the constants. */
  if (!scheme__make_pinned_vector(gc, t->constant_count, scheme_false(),
                                  &constants))
    return false;
  for (size_t k = 0; k < t->constant_count; k++)
    scheme_vector_set(gc, constants, k, t->constants[k]);

  size_t code_size = t->length * sizeof(*t->code);
  size_t lines_size = t->line_count * sizeof(*t->lines);
  scheme_value name = t->name;
  SCHEME_GC_PROTECT(gc, constants);
  SCHEME_GC_PROTECT(gc, name);
  /* The buffers are counted toward the heap before they exist. */
  void *code = copy_counted(gc, t->code, code_size);
  void *lines = copy_counted(gc, t->lines, lines_size);
  scheme__code *c = NULL;
  if ((code != NULL || code_size == 0) && (lines != NULL || lines_size == 0))
    c = (scheme__code *)scheme_gc_allocate(gc, SCHEME_TYPE_CODE, sizeof(*c));
  SCHEME_GC_UNPROTECT(gc, name);
  SCHEME_GC_UNPROTECT(gc, constants);
  if (c == NULL) {
    scheme__gc_release(gc, code, code != NULL ? code_size : 0);
    scheme__gc_release(gc, lines, lines != NULL ? lines_size : 0);
    return false;
  }
  c->code = code;
  c->length = t->length;
  c->lines = lines;
  c->line_count = t->line_count;
  c->constants = constants;
  c->name = name;
  c->params = t->params;
  c->rest = t->rest;
  c->locals = t->locals;
  c->max_depth = t->max_depth;
  *out = scheme__value_of(&c->header);
  return true;
}

bool scheme__make_closure(scheme_gc *gc, scheme_value code, size_t count,
                          scheme_value *out) {
  if (count > (SIZE_MAX - sizeof(scheme__closure)) / sizeof(scheme_value))
    return false;
  size_t size = sizeof(scheme__closure) + count * sizeof(scheme_value);
  scheme__closure *c = (scheme__closure *)scheme__gc_allocate_quick(
      gc, SCHEME_TYPE_CLOSURE, size);
  if (c == NULL) {
    SCHEME_GC_PROTECT(gc, code);
    c = (scheme__closure *)scheme_gc_allocate(gc, SCHEME_TYPE_CLOSURE, size);
    SCHEME_GC_UNPROTECT(gc, code);
    if (c == NULL)
      return false;
  }
  c->code = code;
  c->count = count;
  for (size_t k = 0; k < count; k++)
    c->free[k] = scheme_false();
  *out = scheme__value_of(&c->header);
  return true;
}

bool scheme__make_continuation(scheme_gc *gc, const scheme_value *stack,
                               size_t length, scheme_value winders,
                               scheme_value *out) {
  if (length > SIZE_MAX / sizeof(scheme_value))
    return false;
  size_t size = length * sizeof(scheme_value);
  SCHEME_GC_PROTECT(gc, winders);
  scheme_value *copy_of_stack = size > 0 ? scheme__gc_malloc(gc, size) : NULL;
  scheme__continuation *k = NULL;
  if (copy_of_stack != NULL || size == 0)
    k = (scheme__continuation *)scheme_gc_allocate(gc, SCHEME_TYPE_CONTINUATION,
                                                   sizeof(*k));
  SCHEME_GC_UNPROTECT(gc, winders);
  if (k == NULL) {
    scheme__gc_release(gc, copy_of_stack, copy_of_stack != NULL ? size : 0);
    return false;
  }
  /* Copied only now, after the stack has seen the last collection. */
  if (size > 0)
    memcpy(copy_of_stack, stack, size);
  k->stack = copy_of_stack;
  k->length = length;
  k->winders = winders;
  *out = scheme__value_of(&k->header);
  return true;
}

bool scheme__make_box(scheme_gc *gc, scheme_value value, scheme_value *out) {
  scheme__box *b =
      (scheme__box *)scheme__gc_bump(gc, SCHEME_TYPE_BOX, sizeof(*b));
  if (b == NULL) {
    SCHEME_GC_PROTECT(gc, value);
    b = (scheme__box *)scheme_gc_allocate(gc, SCHEME_TYPE_BOX, sizeof(*b));
    SCHEME_GC_UNPROTECT(gc, value);
    if (b == NULL)
      return false;
  }
  b->value = value;
  *out = scheme__value_of(&b->header);
  return true;
}

bool scheme__make_values(scheme_gc *gc, const scheme_value *values,
                         size_t count, scheme_value *out) {
  if (count == 1) {
    *out = values[0];
    return true;
  }
  if (count > (SIZE_MAX - sizeof(scheme__values)) / sizeof(scheme_value))
    return false;
  scheme__values *v = (scheme__values *)scheme_gc_allocate(
      gc, SCHEME_TYPE_VALUES, sizeof(*v) + count * sizeof(scheme_value));
  if (v == NULL)
    return false;
  v->count = count;
  for (size_t k = 0; k < count; k++)
    v->values[k] = values[k];
  *out = scheme__value_of(&v->header);
  return true;
}

const char *scheme__procedure_name(scheme_value procedure, size_t *len) {
  if (scheme__has_type(procedure, SCHEME_TYPE_PRIMITIVE)) {
    const char *name = scheme__primitive_of(procedure)->name;
    *len = strlen(name);
    return name;
  }
  if (scheme__has_type(procedure, SCHEME_TYPE_CLOSURE)) {
    scheme_value code = scheme__closure_of(procedure)->code;
    scheme_value name = scheme__code_of(code)->name;
    if (scheme_is_symbol(name))
      return (const char *)scheme_symbol_name_utf8(name, len);
  }
  return NULL;
}
