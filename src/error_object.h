/*
 * Error objects: what error and the standard procedures raise on failure.
 */

#ifndef SCHEME_ERROR_OBJECT_H
#define SCHEME_ERROR_OBJECT_H

#include "gc.h"
#include "lexer.h"

typedef enum {
  SCHEME_ERROR_KIND_GENERAL,
  /* Raised by read on malformed input. */
  SCHEME_ERROR_KIND_READ,
  /* Raised when a file cannot be opened. */
  SCHEME_ERROR_KIND_FILE
} scheme_error_kind;

typedef struct {
  scheme__object header;
  uint8_t kind; /* scheme_error_kind */
  scheme_value message;
  scheme_value irritants;         /* a list */
  scheme_lexer_position position; /* where it was raised; line 0 if unknown */
  scheme_value file;              /* the name of its file, a symbol, or #f */
  scheme_value tag;               /* a kind that a module chose, or #f */
} scheme__error_object;

static inline bool scheme_is_error_object(scheme_value v) {
  return scheme__is_object(v) &&
         scheme__object_of(v)->type == SCHEME_TYPE_ERROR_OBJECT;
}

static inline scheme__error_object *scheme__error_object_of(scheme_value v) {
  assert(scheme_is_error_object(v));
  return (scheme__error_object *)scheme__object_of(v);
}

/** @return false if memory is exhausted; *out is then unchanged. */
bool scheme_make_error_object(scheme_gc *gc, scheme_error_kind kind,
                              scheme_value message, scheme_value irritants,
                              scheme_lexer_position position, scheme_value file,
                              scheme_value *out);

static inline scheme_error_kind scheme_error_object_kind(scheme_value v) {
  return (scheme_error_kind)scheme__error_object_of(v)->kind;
}

static inline scheme_value scheme_error_object_tag(scheme_value v) {
  return scheme__error_object_of(v)->tag;
}

static inline scheme_value scheme_error_object_message(scheme_value v) {
  return scheme__error_object_of(v)->message;
}

static inline scheme_value scheme_error_object_irritants(scheme_value v) {
  return scheme__error_object_of(v)->irritants;
}

static inline scheme_lexer_position
scheme_error_object_position(scheme_value v) {
  return scheme__error_object_of(v)->position;
}

static inline scheme_value scheme_error_object_file(scheme_value v) {
  return scheme__error_object_of(v)->file;
}

#endif
