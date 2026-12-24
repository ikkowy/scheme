#include "environment.h"

static scheme__environment *environment_of(scheme_value v)
{
    assert(scheme_is_environment(v));
    return (scheme__environment *)scheme__object_of(v);
}

bool scheme_make_environment(scheme_gc *gc, scheme_value *out)
{
    idmap *cells = idmap_new();
    if (cells == NULL)
        return false;
    scheme__environment *env = (scheme__environment *)scheme_gc_allocate(
        gc, SCHEME_TYPE_ENVIRONMENT, sizeof(*env));
    if (env == NULL) {
        idmap_free(cells);
        return false;
    }
    scheme__gc_account(gc, idmap_memory_size(cells));
    env->cells = cells;
    env->system = scheme_false();
    *out = scheme__value_of(&env->header);
    return true;
}

bool scheme__environment_cell(scheme_gc *gc, scheme_value env,
                              scheme_value symbol, scheme_value *out)
{
    uintptr_t found;
    if (idmap_get(environment_of(env)->cells, symbol, &found)) {
        *out = found;
        return true;
    }

    SCHEME_GC_PROTECT(gc, env);
    SCHEME_GC_PROTECT(gc, symbol);
    scheme__cell *cell = (scheme__cell *)scheme_gc_allocate(
        gc, SCHEME_TYPE_CELL, sizeof(*cell));
    SCHEME_GC_UNPROTECT(gc, symbol);
    SCHEME_GC_UNPROTECT(gc, env);
    if (cell == NULL)
        return false;
    cell->name = symbol;
    cell->value = scheme__unassigned();

    idmap *cells = environment_of(env)->cells;
    size_t before = idmap_memory_size(cells);
    scheme_value v = scheme__value_of(&cell->header);
    if (!idmap_put(cells, symbol, v))
        return false;
    scheme__gc_account(gc, idmap_memory_size(cells) - before);
    *out = v;
    return true;
}

bool scheme__environment_find(scheme_value env, scheme_value symbol,
                              scheme_value *out)
{
    uintptr_t cell;
    if (!idmap_get(environment_of(env)->cells, symbol, &cell))
        return false;
    *out = cell;
    return true;
}

bool scheme_environment_define(scheme_gc *gc, scheme_value env,
                               scheme_value symbol, scheme_value value)
{
    scheme_value cell;
    SCHEME_GC_PROTECT(gc, value);
    bool ok = scheme__environment_cell(gc, env, symbol, &cell);
    SCHEME_GC_UNPROTECT(gc, value);
    if (ok)
        scheme__cell_of(cell)->value = value;
    return ok;
}

bool scheme_environment_lookup(scheme_value env, scheme_value symbol,
                               scheme_value *out)
{
    uintptr_t cell;
    if (!idmap_get(environment_of(env)->cells, symbol, &cell)
        || scheme__is_unassigned(scheme__cell_of(cell)->value))
        return false;
    *out = scheme__cell_of(cell)->value;
    return true;
}

bool scheme__environment_import(scheme_gc *gc, scheme_value to,
                                scheme_value from)
{
    SCHEME_GC_PROTECT(gc, to);
    SCHEME_GC_PROTECT(gc, from);
    const idmap *cells = environment_of(from)->cells;
    size_t index = 0;
    uintptr_t symbol, cell;
    bool ok = true;
    while (ok && idmap_next(cells, &index, &symbol, &cell)) {
        scheme_value value = scheme__cell_of(cell)->value;
        if (!scheme__is_unassigned(value))
            ok = scheme_environment_define(gc, to, symbol, value);
    }
    SCHEME_GC_UNPROTECT(gc, from);
    SCHEME_GC_UNPROTECT(gc, to);
    return ok;
}
