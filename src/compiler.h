/*
 * Compiler from expressions and definitions to bytecode.
 *
 * Compilation works without recursion, so nesting depth is limited only by
 * memory. For now the syntax consists of the primitive expression types and
 * define and begin.
 */

#ifndef SCHEME_COMPILER_H
#define SCHEME_COMPILER_H

#include "reader.h"

typedef struct {
  /* A short English description. */
  const char *message;
  /*
   * The faulty form, possibly made by a macro. Nothing keeps it alive
   * but what the caller roots.
   */
  scheme_value form;
  /* Where the faulty form begins; line 0 if unknown. */
  scheme_lexer_position position;
  /* Holds the message if it comes from the program. */
  char text[200];
} scheme_syntax_error;

/**
 * Whether the compiler optimizes on the calling thread, true by default;
 * tests turn it off to compare.
 */
extern _Thread_local bool scheme__compiler_optimizes;

/**
 * Compiles a top-level form into a procedure without parameters that
 * evaluates it. Global variables refer to the environment env; the form's
 * literal constants become immutable.
 *
 * @param map    Where the form came from, for error positions; may be NULL.
 * @param error  Describes a syntax error; may be NULL.
 * @return SCHEME_ERROR_SYNTAX if the form is not a valid expression or
 *         definition.
 */
scheme_status scheme_compile(scheme_gc *gc, scheme_value env, scheme_value form,
                             const scheme_source_map *map, scheme_value *out,
                             scheme_syntax_error *error);

/** The feature identifiers that cond-expand knows, and their count. */
extern const char *const scheme__features[];
extern const size_t scheme__feature_count;

#endif
