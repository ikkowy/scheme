/*
 * Environments: the global variables of a program.
 *
 * Each variable lives in a cell, which compiled code refers to directly. A
 * cell exists from the first reference on, unbound until it is defined.
 */

#ifndef SCHEME_ENVIRONMENT_H
#define SCHEME_ENVIRONMENT_H

#include "gc.h"
#include "idmap.h"

typedef struct {
  scheme__object header;
  idmap *cells;    /* symbol to cell */
  idmap *imported; /* symbol to the cell it was imported as */
  /* Where the standard procedures live unchanged; #f for this one. */
  scheme_value system;
} scheme__environment;

typedef struct {
  scheme__object header;
  scheme_value name;
  scheme_value value; /* unassigned while unbound */
} scheme__cell;

static inline bool scheme_is_environment(scheme_value v) {
  return scheme__is_object(v) &&
         scheme__object_of(v)->type == SCHEME_TYPE_ENVIRONMENT;
}

static inline scheme__cell *scheme__cell_of(scheme_value v) {
  assert(scheme__is_object(v) &&
         scheme__object_of(v)->type == SCHEME_TYPE_CELL);
  return (scheme__cell *)scheme__object_of(v);
}

/** @return false if memory is exhausted; *out is then unchanged. */
bool scheme_make_environment(scheme_gc *gc, scheme_value *out);

/**
 * Finds the cell of a variable, creating an unbound one if there is none.
 *
 * @return false if memory is exhausted; *out is then unchanged.
 */
bool scheme__environment_cell(scheme_gc *gc, scheme_value env,
                              scheme_value symbol, scheme_value *out);

static inline scheme__environment *scheme__environment_of(scheme_value v) {
  assert(scheme_is_environment(v));
  return (scheme__environment *)scheme__object_of(v);
}

/** Stores value in a cell, as every store into a cell must happen. */
void scheme__environment_set_cell(scheme_gc *gc, scheme_value cell,
                                  scheme_value value);

/** The cell of a variable if there is one, bound or not. */
bool scheme__environment_find(scheme_value env, scheme_value symbol,
                              scheme_value *out);

/**
 * Makes a variable refer to the cell of another environment's variable.
 *
 * @return false if memory is exhausted.
 */
bool scheme__environment_link(scheme_gc *gc, scheme_value env,
                              scheme_value symbol, scheme_value cell);

/** Whether a variable still refers to the cell it was imported as. */
bool scheme__environment_is_imported(scheme_value env, scheme_value symbol);

/**
 * Like scheme__environment_cell(), but a variable that was imported gets a
 * cell of its own, so that defining it leaves the imported one alone. The
 * new cell starts with the imported value, which the variable keeps until
 * a definition runs, if one ever does.
 */
bool scheme__environment_own_cell(scheme_gc *gc, scheme_value env,
                                  scheme_value symbol, scheme_value *out);

/** What an environment holds for a variable, saved to restore it. */
typedef struct {
  scheme_value cell;     /* #f if there is none */
  scheme_value imported; /* #f if the variable was not imported */
} scheme__environment_entry;

scheme__environment_entry scheme__environment_save(scheme_value env,
                                                   scheme_value symbol);

/**
 * Restores what was saved. Since the environment has only gained entries
 * in between, this takes no memory.
 */
void scheme__environment_restore(scheme_gc *gc, scheme_value env,
                                 scheme_value symbol,
                                 scheme__environment_entry entry);

/** @return false if memory is exhausted. */
bool scheme_environment_define(scheme_gc *gc, scheme_value env,
                               scheme_value symbol, scheme_value value);

/** @return false if the variable is unbound; *out is then unchanged. */
bool scheme_environment_lookup(scheme_value env, scheme_value symbol,
                               scheme_value *out);

/**
 * Defines in to every variable bound in from, with its present value, but
 * those whose names start with %, which belong to the implementation.
 *
 * @return false if memory is exhausted.
 */
bool scheme__environment_import(scheme_gc *gc, scheme_value to,
                                scheme_value from);

#endif
