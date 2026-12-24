#include "value.h"

#include "gc.h"

bool scheme_make_pair(scheme_gc *gc, scheme_value car, scheme_value cdr,
                      scheme_value *out)
{
    scheme__pair *p = (scheme__pair *)scheme__gc_allocate_quick(
        gc, SCHEME_TYPE_PAIR, sizeof(*p));
    if (p == NULL) {
        SCHEME_GC_PROTECT(gc, car);
        SCHEME_GC_PROTECT(gc, cdr);
        p = (scheme__pair *)scheme_gc_allocate(gc, SCHEME_TYPE_PAIR,
                                               sizeof(*p));
        SCHEME_GC_UNPROTECT(gc, cdr);
        SCHEME_GC_UNPROTECT(gc, car);
        if (p == NULL)
            return false;
    }
    p->car = car;
    p->cdr = cdr;
    *out = scheme__value_of(&p->header);
    return true;
}
