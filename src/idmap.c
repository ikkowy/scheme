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
};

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

idmap *idmap_new(void) {
  idmap *map = malloc(sizeof(*map));
  if (map == NULL)
    return NULL;
  map->cap = 16;
  map->count = 0;
  map->slots = calloc(map->cap, sizeof(entry));
  if (map->slots == NULL) {
    free(map);
    return NULL;
  }
  return map;
}

void idmap_free(idmap *map) {
  if (map == NULL)
    return;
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
  idmap bigger = {calloc(map->cap * 2, sizeof(entry)), map->cap * 2,
                  map->count};
  if (bigger.slots == NULL)
    return false;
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
  idmap rekeyed = {calloc(map->cap, sizeof(entry)), map->cap, 0};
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
