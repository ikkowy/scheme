#include "idmap.h"

#include <assert.h>
#include <stdlib.h>

typedef struct {
  uintptr_t key;
  uintptr_t value;
} entry;

/* Open addressing with linear probing; a zero key marks a free slot. */
struct idmap {
  entry *slots;
  size_t cap;
  size_t count;
  const idmap_counter *counter; /* NULL if not counted */
};

static bool take(const idmap_counter *counter, size_t bytes) {
  return counter == NULL || counter->take(counter->context, bytes);
}

static void give(const idmap_counter *counter, size_t bytes) {
  if (counter != NULL)
    counter->give(counter->context, bytes);
}

static size_t hash(uintptr_t key) {
  /* Fibonacci hashing spreads aligned addresses over all slots. */
  uint64_t h = (uint64_t)key * 0x9e3779b97f4a7c15u;
  return (size_t)(h ^ (h >> 32));
}

static entry *find(const idmap *map, uintptr_t key) {
  size_t mask = map->cap - 1;
  for (size_t i = hash(key) & mask;; i = (i + 1) & mask) {
    if (map->slots[i].key == key || map->slots[i].key == 0)
      return &map->slots[i];
  }
}

enum { INITIAL_CAP = 16 };

idmap *idmap_new_counted(const idmap_counter *counter) {
  size_t size = sizeof(idmap) + INITIAL_CAP * sizeof(entry);
  if (!take(counter, size))
    return NULL;
  idmap *map = malloc(sizeof(*map));
  entry *slots = calloc(INITIAL_CAP, sizeof(entry));
  if (map == NULL || slots == NULL) {
    free(map);
    free(slots);
    give(counter, size);
    return NULL;
  }
  *map = (idmap){slots, INITIAL_CAP, 0, counter};
  return map;
}

idmap *idmap_new(void) { return idmap_new_counted(NULL); }

void idmap_free(idmap *map) {
  if (map == NULL)
    return;
  give(map->counter, idmap_memory_size(map));
  free(map->slots);
  free(map);
}

bool idmap_get(const idmap *map, uintptr_t key, uintptr_t *value) {
  assert(key != 0);
  const entry *e = find(map, key);
  if (e->key == 0)
    return false;
  *value = e->value;
  return true;
}

static bool grow(idmap *map) {
  if (map->cap > SIZE_MAX / 2 / sizeof(entry))
    return false;
  size_t more = map->cap * 2 * sizeof(entry);
  if (!take(map->counter, more))
    return false;
  idmap bigger = {calloc(map->cap * 2, sizeof(entry)), map->cap * 2, map->count,
                  map->counter};
  if (bigger.slots == NULL) {
    give(map->counter, more);
    return false;
  }
  give(map->counter, map->cap * sizeof(entry));
  for (size_t i = 0; i < map->cap; i++) {
    if (map->slots[i].key != 0)
      *find(&bigger, map->slots[i].key) = map->slots[i];
  }
  free(map->slots);
  *map = bigger;
  return true;
}

bool idmap_put(idmap *map, uintptr_t key, uintptr_t value) {
  assert(key != 0);
  entry *e = find(map, key);
  if (e->key == 0) {
    /* Keep the load factor at most 3/4. */
    if ((map->count + 1) * 4 > map->cap * 3) {
      if (!grow(map))
        return false;
      e = find(map, key);
    }
    e->key = key;
    map->count++;
  }
  e->value = value;
  return true;
}

void idmap_remove(idmap *map, uintptr_t key) {
  assert(key != 0);
  entry *e = find(map, key);
  if (e->key == 0)
    return;
  /* Moves later entries of the probe sequence back over the gap. */
  size_t mask = map->cap - 1;
  size_t gap = (size_t)(e - map->slots);
  for (size_t j = (gap + 1) & mask; map->slots[j].key != 0;
       j = (j + 1) & mask) {
    size_t home = hash(map->slots[j].key) & mask;
    /* It stays unless its home lies cyclically in (gap, j]. */
    bool stays = gap <= j ? gap < home && home <= j : gap < home || home <= j;
    if (!stays) {
      map->slots[gap] = map->slots[j];
      gap = j;
    }
  }
  map->slots[gap] = (entry){0, 0};
  map->count--;
}

size_t idmap_count(const idmap *map) { return map->count; }

bool idmap_next(const idmap *map, size_t *index, uintptr_t *key,
                uintptr_t *value) {
  for (; *index < map->cap; ++*index) {
    const entry *e = &map->slots[*index];
    if (e->key != 0) {
      *key = e->key;
      *value = e->value;
      ++*index;
      return true;
    }
  }
  return false;
}

size_t idmap_memory_size(const idmap *map) {
  return sizeof(*map) + map->cap * sizeof(entry);
}

bool idmap_rekey(idmap *map, uintptr_t (*rekey)(void *context, uintptr_t key),
                 void *context) {
  idmap rekeyed = {calloc(map->cap, sizeof(entry)), map->cap, 0, map->counter};
  if (rekeyed.slots == NULL)
    return false;
  for (size_t i = 0; i < map->cap; i++) {
    if (map->slots[i].key == 0)
      continue;
    uintptr_t key = rekey(context, map->slots[i].key);
    if (key != 0) {
      entry *e = find(&rekeyed, key);
      assert(e->key == 0);
      *e = (entry){key, map->slots[i].value};
      rekeyed.count++;
    }
  }
  free(map->slots);
  *map = rekeyed;
  return true;
}
