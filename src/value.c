#include "value.h"

#include "gc.h"

bool scheme__make_pair_slow(scheme_gc *gc, scheme_value car, scheme_value cdr,
                            scheme_value *out) {
  SCHEME_GC_PROTECT(gc, car);
  SCHEME_GC_PROTECT(gc, cdr);
  scheme__pair *p =
      (scheme__pair *)scheme_gc_allocate(gc, SCHEME_TYPE_PAIR, sizeof(*p));
  SCHEME_GC_UNPROTECT(gc, cdr);
  SCHEME_GC_UNPROTECT(gc, car);
  if (p == NULL)
    return false;
  p->car = car;
  p->cdr = cdr;
  *out = scheme__value_of(&p->header);
  return true;
}

bool scheme__list_length(scheme_value v, size_t *out) {
  size_t n = 0;
  scheme_value slow = v;
  while (scheme_is_pair(v)) {
    v = scheme_cdr(v);
    n++;
    if (n % 2 == 0) {
      slow = scheme_cdr(slow);
      if (scheme_is_eq(slow, v) && scheme_is_pair(v))
        return false;
    }
  }
  *out = n;
  return scheme_is_empty_list(v);
}
