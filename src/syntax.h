/*
 * Syntactic objects of the macro expander: renamed identifiers, macros
 * defined by syntax-rules, and their expansion.
 *
 * Expanding a macro renames every identifier its template inserts. A
 * renamed identifier remembers where the macro was defined, so that it
 * refers to the binding visible there, and binding it does not capture
 * identifiers of the macro's user.
 */

#ifndef SCHEME_SYNTAX_H
#define SCHEME_SYNTAX_H

#include "gc.h"

typedef struct {
  scheme__object header;
  scheme_value name;  /* the identifier that was renamed */
  scheme_value env;   /* the global environment of the macro */
  scheme_value token; /* the compilation scope belongs to, or #f */
  void *scope;        /* the macro's local scope, or NULL */
} scheme__identifier;

typedef struct {
  scheme__object header;
  scheme_value name;     /* a symbol, for messages */
  scheme_value literals; /* a list of identifiers */
  scheme_value rules;    /* a list of (pattern template) lists */
  scheme_value ellipsis; /* an identifier */
  scheme_value env;
  scheme_value token;
  void *scope;
} scheme__macro;

static inline bool scheme__is_renamed(scheme_value v) {
  return scheme__is_object(v) &&
         scheme__object_of(v)->type == SCHEME_TYPE_IDENTIFIER;
}

static inline scheme__identifier *scheme__identifier_of(scheme_value v) {
  assert(scheme__is_renamed(v));
  return (scheme__identifier *)scheme__object_of(v);
}

static inline bool scheme__is_macro(scheme_value v) {
  return scheme__is_object(v) &&
         scheme__object_of(v)->type == SCHEME_TYPE_MACRO;
}

static inline scheme__macro *scheme__macro_of(scheme_value v) {
  assert(scheme__is_macro(v));
  return (scheme__macro *)scheme__object_of(v);
}

/** @return false if memory is exhausted; *out is then unchanged. */
bool scheme__make_identifier(scheme_gc *gc, scheme_value name, scheme_value env,
                             scheme_value token, void *scope,
                             scheme_value *out);

/** A symbol or a renamed identifier. */
bool scheme__is_identifier(scheme_value v);

/** The symbol an identifier was renamed from, through all renamings. */
scheme_value scheme__identifier_symbol(scheme_value v);

/** A growable array of values that is a root of the collector. */
typedef struct {
  scheme_gc *gc;
  scheme__gc_root root;
  size_t cap;
} scheme__rooted;

/** Registers an empty array; release it in reverse order of creation. */
void scheme__rooted_init(scheme_gc *gc, scheme__rooted *r);

bool scheme__rooted_push(scheme__rooted *r, scheme_value v);

void scheme__rooted_release(scheme_gc *gc, scheme__rooted *r);

/**
 * Copies a datum with every renamed identifier replaced by its symbol.
 * Returns the datum itself if it contains none. Copies stay in keep.
 */
scheme_status scheme__syntax_to_datum(scheme_gc *gc, scheme__rooted *keep,
                                      scheme_value datum, scheme_value *out);

/** What the expander needs to know about the place of a macro use. */
typedef struct {
  scheme_gc *gc;
  scheme__rooted *keep; /* holds what expansion creates */
  /* Whether an identifier of the use and a literal of the macro refer
     to the same binding. */
  bool (*is_same_binding)(void *context, scheme_value identifier,
                          scheme_value macro, scheme_value literal);
  void *context;
  /* Describes a failure. */
  const char *message;
  scheme_value culprit;
} scheme__expander;

/**
 * Sets *acyclic to whether form has no cycle through its pairs and vectors;
 * it may share structure.
 */
scheme_status scheme__check_acyclic(scheme_gc *gc, scheme_value form,
                                    bool *acyclic);

/**
 * Makes a macro from a syntax-rules form. On SCHEME_ERROR_SYNTAX, the
 * expander's message and culprit tell what is wrong.
 */
scheme_status scheme__make_syntax_rules(scheme__expander *e, scheme_value spec,
                                        scheme_value name, scheme_value env,
                                        scheme_value token, void *scope,
                                        scheme_value *out);

/**
 * Expands a use of a macro. On SCHEME_ERROR_SYNTAX, the expander's message
 * and culprit tell what is wrong.
 */
scheme_status scheme__expand(scheme__expander *e, scheme_value macro,
                             scheme_value form, scheme_value *out);

#endif
