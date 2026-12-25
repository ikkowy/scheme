/*
 * Reader: turns the textual representation of data into data.
 *
 * Data are read without recursion, so nesting depth is limited only by
 * memory. The data read are mutable.
 */

#ifndef SCHEME_READER_H
#define SCHEME_READER_H

#include "port.h"

/**
 * Where the data read came from in the source. Entries are found by
 * address: they stay valid while the data are alive and unchanged, and
 * may be found for unrelated objects once the data are collected.
 */
typedef struct scheme_source_map scheme_source_map;

typedef enum {
  /* The lexer_error field says which. */
  SCHEME_READ_ERROR_LEXICAL,
  SCHEME_READ_ERROR_UNEXPECTED_CLOSE,
  SCHEME_READ_ERROR_UNEXPECTED_DOT,
  /* Only one datum may follow a dot. */
  SCHEME_READ_ERROR_DATUM_AFTER_DOT,
  /* The input ends inside a datum. */
  SCHEME_READ_ERROR_UNEXPECTED_EOF,
  /* Number syntax without a value, such as 1/0. */
  SCHEME_READ_ERROR_INVALID_NUMBER,
  /* A bytevector element that is not an exact integer from 0 to 255. */
  SCHEME_READ_ERROR_INVALID_BYTE,
  SCHEME_READ_ERROR_UNDEFINED_LABEL,
  SCHEME_READ_ERROR_DUPLICATE_LABEL,
  /* A label that stands for nothing but itself, such as #0=#0#. */
  SCHEME_READ_ERROR_LABEL_LOOP
} scheme_read_error_kind;

typedef struct {
  scheme_read_error_kind kind;
  scheme_lexer_position position;
  scheme_lexer_error lexer_error;
} scheme_read_error;

/**
 * The map follows the data as the collector moves them, so it must be freed
 * before gc.
 *
 * @return NULL on allocation failure.
 */
scheme_source_map *scheme_source_map_new(scheme_gc *gc);

/** Accepts NULL. */
void scheme_source_map_free(scheme_source_map *map);

/**
 * Names the file the data come from, which files they include are found
 * relative to.
 *
 * @return false if memory is exhausted.
 */
bool scheme_source_map_set_name(scheme_source_map *map, const char *name);

/** The name of the file, or NULL if it has none. */
const char *scheme_source_map_name(const scheme_source_map *map);

/** Where a list or vector begins. */
bool scheme_source_map_find(const scheme_source_map *map, scheme_value datum,
                            scheme_lexer_position *out);

/** Where the datum in the car of a pair of a list begins. */
bool scheme_source_map_find_car(const scheme_source_map *map, scheme_value pair,
                                scheme_lexer_position *out);

/** A short English description of the error. */
const char *scheme_read_error_message(const scheme_read_error *error);

/**
 * Reads the next datum from a textual input port, or the end-of-file object
 * if there is none before the end of input. Syntax errors yield
 * SCHEME_ERROR_READ and are described in *error if error is not NULL; the
 * input up to the faulty token is consumed. If map is not NULL, the
 * positions of the lists and vectors read and of their elements are added.
 */
scheme_status scheme_read(scheme_gc *gc, scheme_value port,
                          scheme_source_map *map, scheme_value *out,
                          scheme_read_error *error);

#endif
