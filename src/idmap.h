/*
 * Hash map from non-zero word-sized keys, such as object addresses, to
 * word-sized values.
 */

#ifndef IDMAP_H
#define IDMAP_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct idmap idmap;

/** Accounts for the memory of maps, such as toward a limit. */
typedef struct {
  /** Whether bytes more may be taken. */
  bool (*take)(void *context, size_t bytes);
  /** Gives back bytes taken before. */
  void (*give)(void *context, size_t bytes);
  void *context;
} idmap_counter;

/** Returns NULL on allocation failure. */
idmap *idmap_new(void);

/**
 * Like idmap_new(), but asks counter before taking memory, and fails if it
 * refuses. The counter must outlive the map.
 */
idmap *idmap_new_counted(const idmap_counter *counter);

/** Accepts NULL. */
void idmap_free(idmap *map);

/** Looks up key; *value is unchanged if it is missing. */
bool idmap_get(const idmap *map, uintptr_t key, uintptr_t *value);

/**
 * Sets the value of key, which must not be zero.
 *
 * @return false on allocation failure; the map is then unchanged.
 */
bool idmap_put(idmap *map, uintptr_t key, uintptr_t value);

/** Removes key if it is there, which takes no memory. */
void idmap_remove(idmap *map, uintptr_t key);

size_t idmap_count(const idmap *map);

/** The bytes the map occupies, including its own structure. */
size_t idmap_memory_size(const idmap *map);

/**
 * Iterates over the entries, starting with *index set to zero. Returns
 * false when there are no more; the map must not change in between.
 */
bool idmap_next(const idmap *map, size_t *index, uintptr_t *key,
                uintptr_t *value);

/**
 * Replaces every key k by rekey(context, k), dropping the entry if that
 * gives zero. New keys must be distinct.
 *
 * @return false on allocation failure; the map is then unchanged.
 */
bool idmap_rekey(idmap *map, uintptr_t (*rekey)(void *context, uintptr_t key),
                 void *context);

#endif
