#include "check.h"
#include "idmap.h"

#include <stdlib.h>

static void test_basic(void) {
  idmap *map = idmap_new();
  CHECK(map != NULL);
  uintptr_t v = 7;
  CHECK(!idmap_get(map, 1, &v));
  CHECK_EQ_INT(v, 7);
  CHECK_EQ_INT(idmap_count(map), 0);

  CHECK(idmap_put(map, 1, 10));
  CHECK(idmap_put(map, 2, 0));
  CHECK(idmap_get(map, 1, &v));
  CHECK_EQ_INT(v, 10);
  CHECK(idmap_get(map, 2, &v));
  CHECK_EQ_INT(v, 0);
  CHECK_EQ_INT(idmap_count(map), 2);

  CHECK(idmap_put(map, 1, 11));
  CHECK(idmap_get(map, 1, &v));
  CHECK_EQ_INT(v, 11);
  CHECK_EQ_INT(idmap_count(map), 2);

  CHECK(idmap_put(map, UINTPTR_MAX, 3));
  CHECK(idmap_get(map, UINTPTR_MAX, &v));
  CHECK_EQ_INT(v, 3);
  idmap_free(map);
  idmap_free(NULL);
}

/* Keys that look like aligned addresses, many of them. */
static void test_growth(void) {
  enum { N = 100000 };
  idmap *map = idmap_new();
  for (uintptr_t i = 1; i <= N; i++)
    CHECK(idmap_put(map, i * 16, i));
  CHECK_EQ_INT(idmap_count(map), N);

  size_t missing = 0, wrong = 0;
  for (uintptr_t i = 1; i <= N; i++) {
    uintptr_t v;
    if (!idmap_get(map, i * 16, &v))
      missing++;
    else if (v != i)
      wrong++;
  }
  CHECK_EQ_INT(missing, 0);
  CHECK_EQ_INT(wrong, 0);

  uintptr_t v;
  size_t absent = 0;
  for (uintptr_t i = 1; i <= N; i++)
    absent += !idmap_get(map, i * 16 + 8, &v);
  CHECK_EQ_INT(absent, N);
  idmap_free(map);
}

static void test_iteration(void) {
  enum { N = 1000 };
  idmap *map = idmap_new();
  size_t index = 0;
  uintptr_t key, value;
  CHECK(!idmap_next(map, &index, &key, &value));

  for (uintptr_t i = 1; i <= N; i++)
    CHECK(idmap_put(map, i * 8, i * 8 + 1));
  char *seen = calloc(N + 1, 1);
  size_t count = 0, bad = 0;
  index = 0;
  while (idmap_next(map, &index, &key, &value)) {
    count++;
    if (key % 8 != 0 || key / 8 > N || value != key + 1 || seen[key / 8])
      bad++;
    else
      seen[key / 8] = 1;
  }
  CHECK_EQ_INT(count, N);
  CHECK_EQ_INT(bad, 0);
  free(seen);
  idmap_free(map);
}

static void test_removal(void) {
  /* Few distinct keys, so that probe sequences overlap and wrap around. */
  enum { KEYS = 24, STEPS = 200000 };
  uintptr_t expected[KEYS + 1] = {0};
  bool present[KEYS + 1] = {false};
  size_t count = 0;
  uint32_t state = 1;
  idmap *map = idmap_new();
  for (int step = 0; step < STEPS; step++) {
    state = state * 1103515245u + 12345u;
    uintptr_t key = 1 + (state >> 8) % KEYS;
    if ((state >> 4) % 3 == 0) {
      idmap_remove(map, key);
      count -= present[key];
      present[key] = false;
    } else {
      CHECK(idmap_put(map, key, step));
      count += !present[key];
      present[key] = true;
      expected[key] = (uintptr_t)step;
    }
    CHECK_EQ_INT(idmap_count(map), count);
    uintptr_t probe = 1 + (state >> 16) % KEYS, v;
    CHECK(idmap_get(map, probe, &v) == present[probe]);
    if (present[probe])
      CHECK_EQ_INT(v, expected[probe]);
  }
  for (uintptr_t key = 1; key <= KEYS; key++) {
    uintptr_t v;
    CHECK(idmap_get(map, key, &v) == present[key]);
  }
  idmap_remove(map, KEYS + 1);
  CHECK_EQ_INT(idmap_count(map), count);
  idmap_free(map);
}

int main(void) {
  test_basic();
  test_removal();
  test_growth();
  test_iteration();
  return CHECK_DONE();
}
