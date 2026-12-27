#include "environment.h"

#include "symbol.h"

static scheme__environment *environment_of(scheme_value v) {
  assert(scheme_is_environment(v));
  return (scheme__environment *)scheme__object_of(v);
}

bool scheme_make_environment(scheme_gc *gc, scheme_value *out) {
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
  env->imported = NULL;
  env->system = scheme_false();
  *out = scheme__value_of(&env->header);
  return true;
}

/* Puts a value in a map of an environment, accounting for its growth. */
static bool put(scheme_gc *gc, idmap *map, scheme_value key,
                scheme_value value) {
  size_t before = idmap_memory_size(map);
  if (!idmap_put(map, key, value))
    return false;
  scheme__gc_account(gc, idmap_memory_size(map) - before);
  return true;
}

static bool new_cell(scheme_gc *gc, scheme_value env, scheme_value symbol,
                     scheme_value *out) {
  SCHEME_GC_PROTECT(gc, env);
  SCHEME_GC_PROTECT(gc, symbol);
  scheme__cell *cell =
      (scheme__cell *)scheme_gc_allocate(gc, SCHEME_TYPE_CELL, sizeof(*cell));
  SCHEME_GC_UNPROTECT(gc, symbol);
  SCHEME_GC_UNPROTECT(gc, env);
  if (cell == NULL)
    return false;
  cell->name = symbol;
  cell->value = scheme__unassigned();
  scheme_value v = scheme__value_of(&cell->header);
  if (!put(gc, environment_of(env)->cells, symbol, v))
    return false;
  scheme__gc_write_barrier(gc, scheme__object_of(env), v);
  *out = v;
  return true;
}

bool scheme__environment_cell(scheme_gc *gc, scheme_value env,
                              scheme_value symbol, scheme_value *out) {
  uintptr_t found;
  if (idmap_get(environment_of(env)->cells, symbol, &found)) {
    *out = found;
    return true;
  }
  return new_cell(gc, env, symbol, out);
}

bool scheme__environment_link(scheme_gc *gc, scheme_value env,
                              scheme_value symbol, scheme_value cell) {
  scheme__environment *e = environment_of(env);
  if (e->imported == NULL) {
    e->imported = idmap_new();
    if (e->imported == NULL)
      return false;
    scheme__gc_account(gc, idmap_memory_size(e->imported));
  }
  if (!put(gc, e->cells, symbol, cell) || !put(gc, e->imported, symbol, cell))
    return false;
  scheme__gc_write_barrier(gc, &e->header, cell);
  return true;
}

void scheme__environment_set_cell(scheme_gc *gc, scheme_value cell,
                                  scheme_value value) {
  scheme__cell_of(cell)->value = value;
  scheme__gc_write_barrier(gc, scheme__object_of(cell), value);
}

bool scheme__environment_is_imported(scheme_value env, scheme_value symbol) {
  const scheme__environment *e = environment_of(env);
  uintptr_t cell, imported;
  return e->imported != NULL && idmap_get(e->imported, symbol, &imported) &&
         idmap_get(e->cells, symbol, &cell) && cell == imported;
}

bool scheme__environment_own_cell(scheme_gc *gc, scheme_value env,
                                  scheme_value symbol, scheme_value *out) {
  if (!scheme__environment_is_imported(env, symbol))
    return scheme__environment_cell(gc, env, symbol, out);
  /* A cell, which never moves. */
  uintptr_t imported;
  idmap_get(environment_of(env)->imported, symbol, &imported);
  if (!new_cell(gc, env, symbol, out))
    return false;
  scheme__environment_set_cell(gc, *out, scheme__cell_of(imported)->value);
  return true;
}

scheme__environment_entry scheme__environment_save(scheme_value env,
                                                   scheme_value symbol) {
  const scheme__environment *e = environment_of(env);
  uintptr_t cell = scheme_false(), imported = scheme_false();
  idmap_get(e->cells, symbol, &cell);
  if (e->imported != NULL)
    idmap_get(e->imported, symbol, &imported);
  return (scheme__environment_entry){cell, imported};
}

/* Puts back an entry of a map; one that is there takes no memory. */
static void restore_in(idmap *map, scheme_value symbol, scheme_value value) {
  if (scheme_is_false(value)) {
    idmap_remove(map, symbol);
  } else {
    bool ok = idmap_put(map, symbol, value);
    assert(ok);
    (void)ok;
  }
}

void scheme__environment_restore(scheme_gc *gc, scheme_value env,
                                 scheme_value symbol,
                                 scheme__environment_entry entry) {
  scheme__environment *e = environment_of(env);
  restore_in(e->cells, symbol, entry.cell);
  if (!scheme_is_false(entry.cell))
    scheme__gc_write_barrier(gc, &e->header, entry.cell);
  if (e->imported != NULL)
    restore_in(e->imported, symbol, entry.imported);
}

bool scheme__environment_find(scheme_value env, scheme_value symbol,
                              scheme_value *out) {
  uintptr_t cell;
  if (!idmap_get(environment_of(env)->cells, symbol, &cell))
    return false;
  *out = cell;
  return true;
}

bool scheme_environment_define(scheme_gc *gc, scheme_value env,
                               scheme_value symbol, scheme_value value) {
  scheme_value cell;
  SCHEME_GC_PROTECT(gc, value);
  bool ok = scheme__environment_cell(gc, env, symbol, &cell);
  SCHEME_GC_UNPROTECT(gc, value);
  if (ok)
    scheme__environment_set_cell(gc, cell, value);
  return ok;
}

bool scheme_environment_lookup(scheme_value env, scheme_value symbol,
                               scheme_value *out) {
  uintptr_t cell;
  if (!idmap_get(environment_of(env)->cells, symbol, &cell) ||
      scheme__is_unassigned(scheme__cell_of(cell)->value))
    return false;
  *out = scheme__cell_of(cell)->value;
  return true;
}

bool scheme__environment_import(scheme_gc *gc, scheme_value to,
                                scheme_value from) {
  SCHEME_GC_PROTECT(gc, to);
  SCHEME_GC_PROTECT(gc, from);
  const idmap *cells = environment_of(from)->cells;
  size_t index = 0;
  uintptr_t symbol, cell;
  bool ok = true;
  while (ok && idmap_next(cells, &index, &symbol, &cell)) {
    scheme_value value = scheme__cell_of(cell)->value;
    size_t len;
    const uint8_t *name = scheme_symbol_name_utf8((scheme_value)symbol, &len);
    if (!scheme__is_unassigned(value) && !(len > 0 && name[0] == '%'))
      ok = scheme_environment_define(gc, to, symbol, value);
  }
  SCHEME_GC_UNPROTECT(gc, from);
  SCHEME_GC_UNPROTECT(gc, to);
  return ok;
}
