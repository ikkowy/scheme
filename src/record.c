#include "record.h"

#include "vector.h"

bool scheme_make_record_type(scheme_gc *gc, scheme_value name,
                             scheme_value fields, scheme_value *out)
{
    SCHEME_GC_PROTECT(gc, name);
    SCHEME_GC_PROTECT(gc, fields);
    scheme__record_type *t = (scheme__record_type *)scheme_gc_allocate(
        gc, SCHEME_TYPE_RECORD_TYPE, sizeof(*t));
    SCHEME_GC_UNPROTECT(gc, fields);
    SCHEME_GC_UNPROTECT(gc, name);
    if (t == NULL)
        return false;
    t->name = name;
    t->fields = fields;
    *out = scheme__value_of(&t->header);
    return true;
}

bool scheme_make_record(scheme_gc *gc, scheme_value type, scheme_value *out)
{
    size_t n = scheme_vector_length(scheme__record_type_of(type)->fields);
    SCHEME_GC_PROTECT(gc, type);
    scheme__record *r = (scheme__record *)scheme_gc_allocate(
        gc, SCHEME_TYPE_RECORD, sizeof(*r) + n * sizeof(scheme_value));
    SCHEME_GC_UNPROTECT(gc, type);
    if (r == NULL)
        return false;
    r->type = type;
    r->count = n;
    for (size_t k = 0; k < n; k++)
        r->fields[k] = scheme_false();
    *out = scheme__value_of(&r->header);
    return true;
}
