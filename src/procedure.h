/*
 * Procedures, and the objects the virtual machine builds them from.
 *
 * A procedure is a closure of compiled code, a primitive written in C or a
 * continuation. Names starting with scheme__ are internal to the compiler
 * and the virtual machine.
 */

#ifndef SCHEME_PROCEDURE_H
#define SCHEME_PROCEDURE_H

#include "gc.h"

#include <stddef.h>
#include <stdint.h>

typedef struct scheme_vm scheme_vm;

/**
 * A primitive procedure. args holds argc arguments, already checked against
 * the primitive's arity; they stay valid until the primitive returns unless
 * it asks the virtual machine for a tail call.
 *
 * @return SCHEME_OK with the result in *result, or the reason of failure,
 *         which the virtual machine raises as an error.
 */
typedef scheme_status scheme_primitive_fn(scheme_vm *vm, scheme_value *args,
                                          size_t argc, scheme_value *result);

/** Maximum argument count of a primitive that takes any number. */
#define SCHEME_ANY_ARGS SIZE_MAX

typedef struct {
  scheme__object header;
  scheme_primitive_fn *fn;
  const char *name; /* ASCII that outlives the primitive */
  size_t min_args;
  size_t max_args;
  int op;     /* the instruction doing it inline, or -1 */
  void *data; /* for fn, which reads it with scheme__vm_primitive_data() */
  /* A value for fn, unassigned for none; set with scheme__set_state(). */
  scheme_value state;
} scheme__primitive;

/* The source position of an instruction that can fail. */
typedef struct {
  uint32_t pc;
  uint32_t line;
  uint32_t column;
  uint32_t file; /* the constant naming the file, or SCHEME__NO_FILE */
} scheme__line;

#define SCHEME__NO_FILE UINT32_MAX

typedef struct {
  scheme__object header;
  uint32_t *code;
  size_t length;       /* in words */
  scheme__line *lines; /* sorted by pc */
  size_t line_count;
  scheme_value constants; /* a vector */
  scheme_value name;      /* a symbol, or #f */
  size_t params;          /* required parameters */
  bool rest;              /* whether a rest parameter follows */
  size_t locals;          /* slots after the parameters */
  size_t max_depth;       /* stack slots beyond the locals */
} scheme__code;

/* What scheme__make_code() copies into a code object. */
typedef struct {
  const uint32_t *code;
  size_t length;
  const scheme__line *lines;
  size_t line_count;
  const scheme_value *constants;
  size_t constant_count;
  scheme_value name;
  size_t params;
  bool rest;
  size_t locals;
  size_t max_depth;
} scheme__code_template;

typedef struct {
  scheme__object header;
  scheme_value code;
  size_t count;
  scheme_value free[]; /* free variables, or their boxes */
} scheme__closure;

typedef struct {
  scheme__object header;
  scheme_value *stack; /* copy of the stack below the call */
  size_t length;
  scheme_value winders;
} scheme__continuation;

typedef struct {
  scheme__object header;
  scheme_value value;
} scheme__box;

/* The values of an expression that returns other than one value. */
typedef struct {
  scheme__object header;
  size_t count;
  scheme_value values[];
} scheme__values;

static inline bool scheme__has_type(scheme_value v, scheme_type type) {
  return scheme__is_object(v) && scheme__object_of(v)->type == type;
}

static inline bool scheme_is_procedure(scheme_value v) {
  return scheme__has_type(v, SCHEME_TYPE_CLOSURE) ||
         scheme__has_type(v, SCHEME_TYPE_PRIMITIVE) ||
         scheme__has_type(v, SCHEME_TYPE_CONTINUATION);
}

static inline bool scheme__is_values(scheme_value v) {
  return scheme__has_type(v, SCHEME_TYPE_VALUES);
}

static inline scheme__primitive *scheme__primitive_of(scheme_value v) {
  assert(scheme__has_type(v, SCHEME_TYPE_PRIMITIVE));
  return (scheme__primitive *)scheme__object_of(v);
}

static inline scheme__code *scheme__code_of(scheme_value v) {
  assert(scheme__has_type(v, SCHEME_TYPE_CODE));
  return (scheme__code *)scheme__object_of(v);
}

static inline scheme__closure *scheme__closure_of(scheme_value v) {
  assert(scheme__has_type(v, SCHEME_TYPE_CLOSURE));
  return (scheme__closure *)scheme__object_of(v);
}

static inline scheme__continuation *scheme__continuation_of(scheme_value v) {
  assert(scheme__has_type(v, SCHEME_TYPE_CONTINUATION));
  return (scheme__continuation *)scheme__object_of(v);
}

static inline scheme__box *scheme__box_of(scheme_value v) {
  assert(scheme__has_type(v, SCHEME_TYPE_BOX));
  return (scheme__box *)scheme__object_of(v);
}

static inline scheme__values *scheme__values_of(scheme_value v) {
  assert(scheme__is_values(v));
  return (scheme__values *)scheme__object_of(v);
}

/** Sets the state of a primitive. */
static inline void scheme__set_state(scheme_gc *gc, scheme_value primitive,
                                     scheme_value state) {
  scheme__primitive_of(primitive)->state = state;
  scheme__gc_write_barrier(gc, scheme__object_of(primitive), state);
}

/** @return false if memory is exhausted; *out is then unchanged. */
bool scheme_make_primitive(scheme_gc *gc, scheme_primitive_fn *fn,
                           const char *name, size_t min_args, size_t max_args,
                           scheme_value *out);

/**
 * Copies a template into a new code object. The template's constants must
 * be reachable from roots.
 */
bool scheme__make_code(scheme_gc *gc, const scheme__code_template *t,
                       scheme_value *out);

/** A closure whose free variables are all #f, to be filled in. */
bool scheme__make_closure(scheme_gc *gc, scheme_value code, size_t count,
                          scheme_value *out);

/** Copies length values from an array of roots. */
bool scheme__make_continuation(scheme_gc *gc, const scheme_value *stack,
                               size_t length, scheme_value winders,
                               scheme_value *out);

bool scheme__make_box(scheme_gc *gc, scheme_value value, scheme_value *out);

/**
 * Packs count values from an array of roots. A single value
 * is returned as it is.
 */
bool scheme__make_values(scheme_gc *gc, const scheme_value *values,
                         size_t count, scheme_value *out);

/** The name of a procedure for messages, or NULL if it has none. */
const char *scheme__procedure_name(scheme_value procedure, size_t *len);

#endif
