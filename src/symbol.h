/*
 * Scheme symbols.
 *
 * Symbols are interned: two symbols with the same name are the same object.
 * Names are stored as UTF-8 and compared byte for byte, without Unicode
 * normalization. A symbol that is no longer referenced is reclaimed and
 * removed from the symbol table.
 */

#ifndef SCHEME_SYMBOL_H
#define SCHEME_SYMBOL_H

#include "gc.h"

#include <stddef.h>
#include <stdint.h>

typedef struct {
  scheme__object header;
  size_t hash;
  size_t len; /* of the name in bytes */
  uint8_t name[];
} scheme__symbol;

/* Open addressing with linear probing; NULL marks a free slot. */
struct scheme__symbol_table {
  scheme__symbol **slots;
  size_t cap; /* zero or a power of two */
  size_t count;
  uint64_t key[2]; /* of the hash; zeros unless set */
};

/** Sets the key of the hash of names, before any symbol is made. */
void scheme__symbol_table_set_key(scheme__symbol_table *table,
                                  const uint64_t key[2]);

/**
 * Returns the symbol named by len bytes of valid UTF-8, creating it if it
 * does not exist yet.
 *
 * @return false if memory is exhausted; *out is then unchanged.
 */
bool scheme_intern_utf8(scheme_gc *gc, const uint8_t *name, size_t len,
                        scheme_value *out);

/** @return false if memory is exhausted; *out is then unchanged. */
bool scheme_string_to_symbol(scheme_gc *gc, scheme_value string,
                             scheme_value *out);

/**
 * Returns the name of a symbol as a new, immutable string.
 *
 * @return false if memory is exhausted; *out is then unchanged.
 */
bool scheme_symbol_to_string(scheme_gc *gc, scheme_value symbol,
                             scheme_value *out);

static inline bool scheme_is_symbol(scheme_value v) {
  return scheme__is_object(v) &&
         scheme__object_of(v)->type == SCHEME_TYPE_SYMBOL;
}

/**
 * Returns the name in UTF-8, which is not NUL-terminated. It stays valid as
 * long as the symbol is alive.
 */
const uint8_t *scheme_symbol_name_utf8(scheme_value symbol, size_t *len);

/**
 * Removes unmarked symbols, except old ones if spare_old; called by the
 * collector before sweeping.
 */
void scheme__symbol_table_remove_unmarked(scheme__symbol_table *table,
                                          bool spare_old);

#endif
