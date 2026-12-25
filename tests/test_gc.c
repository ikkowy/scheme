#include "check.h"
#include "gc.h"
#include "symbol.h"
#include "vector.h"

#include <string.h>

/* Builds the list (n-1 ... 1 0). */
static bool make_list(scheme_gc *gc, intptr_t n, scheme_value *out) {
  scheme_value list = scheme_empty_list();
  SCHEME_GC_PROTECT(gc, list);
  for (intptr_t i = 0; i < n; i++) {
    if (!scheme_make_pair(gc, scheme_make_fixnum(i), list, &list)) {
      SCHEME_GC_UNPROTECT(gc, list);
      return false;
    }
  }
  SCHEME_GC_UNPROTECT(gc, list);
  *out = list;
  return true;
}

static bool is_list_intact(scheme_value list, intptr_t n) {
  for (intptr_t i = n - 1; i >= 0; i--) {
    if (!scheme_is_pair(list) || !scheme_is_fixnum(scheme_car(list)) ||
        scheme_fixnum_value(scheme_car(list)) != i)
      return false;
    list = scheme_cdr(list);
  }
  return scheme_is_empty_list(list);
}

/* Whether list holds the k-th numbers below n, the greatest first. */
static bool is_list_intact_sparse(scheme_value list, intptr_t n, intptr_t k) {
  for (intptr_t i = (n - 1) / k * k; i >= 0; i -= k) {
    if (!scheme_is_pair(list) ||
        !scheme_is_eq(scheme_car(list), scheme_make_fixnum(i)))
      return false;
    list = scheme_cdr(list);
  }
  return scheme_is_empty_list(list);
}

static void test_empty(void) {
  scheme_gc *gc = scheme_gc_new();
  CHECK(gc != NULL);
  CHECK_EQ_INT(scheme_gc_object_count(gc), 0);
  CHECK_EQ_INT(scheme_gc_allocated_bytes(gc), 0);
  scheme_gc_collect(gc);
  CHECK_EQ_INT(scheme_gc_object_count(gc), 0);
  scheme_gc_free(gc);
  scheme_gc_free(NULL);
}

static void test_pairs(void) {
  scheme_gc *gc = scheme_gc_new();
  scheme_value p = scheme_false();
  CHECK(scheme_make_pair(gc, scheme_make_fixnum(1), scheme_make_char('a'), &p));
  CHECK(scheme_is_pair(p));
  CHECK_EQ_INT(scheme_type_of(p), SCHEME_TYPE_PAIR);
  CHECK_EQ_INT(scheme_fixnum_value(scheme_car(p)), 1);
  CHECK_EQ_INT(scheme_char_value(scheme_cdr(p)), 'a');

  scheme_set_car(gc, p, scheme_true());
  scheme_set_cdr(gc, p, scheme_empty_list());
  CHECK(scheme_is_eq(scheme_car(p), scheme_true()));
  CHECK(scheme_is_empty_list(scheme_cdr(p)));

  CHECK(!scheme_is_pair(scheme_empty_list()));
  CHECK(!scheme_is_pair(scheme_make_fixnum(0)));
  CHECK(!scheme_is_pair(scheme_make_char(0)));
  CHECK(!scheme_is_pair(scheme_false()));

  CHECK_EQ_INT(scheme_gc_object_count(gc), 1);
  CHECK(scheme_gc_allocated_bytes(gc) > 0);
  scheme_gc_free(gc);
}

static void test_unreachable_objects_are_freed(void) {
  scheme_gc *gc = scheme_gc_new();
  scheme_value list;
  CHECK(make_list(gc, 1000, &list));
  CHECK_EQ_INT(scheme_gc_object_count(gc), 1000);
  scheme_gc_collect(gc);
  CHECK_EQ_INT(scheme_gc_object_count(gc), 0);
  CHECK_EQ_INT(scheme_gc_allocated_bytes(gc), 0);
  scheme_gc_free(gc);
}

static void test_protected_objects_survive(void) {
  scheme_gc *gc = scheme_gc_new();
  scheme_value list = scheme_empty_list();
  SCHEME_GC_PROTECT(gc, list);
  CHECK(make_list(gc, 1000, &list));

  scheme_value garbage;
  CHECK(make_list(gc, 500, &garbage));
  CHECK_EQ_INT(scheme_gc_object_count(gc), 1500);

  scheme_gc_collect(gc);
  CHECK_EQ_INT(scheme_gc_object_count(gc), 1000);
  CHECK(is_list_intact(list, 1000));

  /* Only the head is still referenced from the root. */
  list = scheme_cdr(scheme_cdr(list));
  scheme_gc_collect(gc);
  CHECK_EQ_INT(scheme_gc_object_count(gc), 998);
  CHECK(is_list_intact(list, 998));

  SCHEME_GC_UNPROTECT(gc, list);
  scheme_gc_collect(gc);
  CHECK_EQ_INT(scheme_gc_object_count(gc), 0);
  scheme_gc_free(gc);
}

/* Enough allocation to trigger many automatic collections. */
static void test_automatic_collection(void) {
  scheme_gc *gc = scheme_gc_new();
  scheme_value list = scheme_empty_list();
  SCHEME_GC_PROTECT(gc, list);

  size_t max_objects = 0;
  for (intptr_t i = 0; i < 200000; i++) {
    scheme_value garbage;
    CHECK(scheme_make_pair(gc, scheme_make_fixnum(i), list, &garbage));
    if (i % 10 == 0)
      CHECK(scheme_make_pair(gc, scheme_make_fixnum(i / 10), list, &list));
    if (scheme_gc_object_count(gc) > max_objects)
      max_objects = scheme_gc_object_count(gc);
  }

  CHECK(is_list_intact(list, 20000));
  CHECK(max_objects < 100000);
  SCHEME_GC_UNPROTECT(gc, list);
  scheme_gc_free(gc);
}

/*
 * The list is held in an unprotected local. That is safe, because during
 * each allocation it is only an argument, which scheme_make_pair protects.
 */
static void test_arguments_are_protected(void) {
  enum { LENGTH = 100000 };
  scheme_gc *gc = scheme_gc_new();
  scheme_value list = scheme_empty_list();
  for (intptr_t i = 0; i < LENGTH; i++)
    CHECK(scheme_make_pair(gc, scheme_make_fixnum(i), list, &list));

  scheme_value pair = scheme_false();
  CHECK(scheme_make_pair(gc, list, scheme_empty_list(), &pair));
  CHECK(is_list_intact(scheme_car(pair), LENGTH));
  scheme_gc_free(gc);
}

static void test_cycles(void) {
  scheme_gc *gc = scheme_gc_new();
  scheme_value a = scheme_empty_list(), b = scheme_empty_list();
  SCHEME_GC_PROTECT(gc, a);
  SCHEME_GC_PROTECT(gc, b);
  CHECK(scheme_make_pair(gc, scheme_make_fixnum(1), scheme_empty_list(), &a));
  CHECK(scheme_make_pair(gc, scheme_make_fixnum(2), a, &b));
  scheme_set_cdr(gc, a, b);
  scheme_set_car(gc, a, a);

  scheme_gc_collect(gc);
  CHECK_EQ_INT(scheme_gc_object_count(gc), 2);
  CHECK(scheme_is_eq(scheme_cdr(scheme_cdr(a)), a));

  b = scheme_empty_list();
  scheme_gc_collect(gc);
  CHECK_EQ_INT(scheme_gc_object_count(gc), 2);

  a = scheme_empty_list();
  scheme_gc_collect(gc);
  CHECK_EQ_INT(scheme_gc_object_count(gc), 0);

  SCHEME_GC_UNPROTECT(gc, b);
  SCHEME_GC_UNPROTECT(gc, a);
  scheme_gc_free(gc);
}

static void test_shared_structure(void) {
  scheme_gc *gc = scheme_gc_new();
  scheme_value shared = scheme_empty_list(), top = scheme_empty_list();
  SCHEME_GC_PROTECT(gc, shared);
  SCHEME_GC_PROTECT(gc, top);
  CHECK(make_list(gc, 10, &shared));
  CHECK(scheme_make_pair(gc, shared, shared, &top));
  shared = scheme_empty_list();

  scheme_gc_collect(gc);
  CHECK_EQ_INT(scheme_gc_object_count(gc), 11);
  CHECK(is_list_intact(scheme_car(top), 10));
  CHECK(is_list_intact(scheme_cdr(top), 10));

  SCHEME_GC_UNPROTECT(gc, top);
  SCHEME_GC_UNPROTECT(gc, shared);
  scheme_gc_free(gc);
}

/* Nesting in the car, which a recursive marker would follow on the stack. */
static bool make_deep_tree(scheme_gc *gc, intptr_t depth, scheme_value *out) {
  scheme_value tree = scheme_empty_list();
  SCHEME_GC_PROTECT(gc, tree);
  for (intptr_t i = 0; i < depth; i++) {
    if (!scheme_make_pair(gc, tree, scheme_make_fixnum(i), &tree)) {
      SCHEME_GC_UNPROTECT(gc, tree);
      return false;
    }
  }
  SCHEME_GC_UNPROTECT(gc, tree);
  *out = tree;
  return true;
}

static bool is_deep_tree_intact(scheme_value tree, intptr_t depth) {
  for (intptr_t i = depth - 1; i >= 0; i--) {
    if (!scheme_is_pair(tree) || scheme_fixnum_value(scheme_cdr(tree)) != i)
      return false;
    tree = scheme_car(tree);
  }
  return scheme_is_empty_list(tree);
}

static void test_deep_nesting(void) {
  enum { DEPTH = 1000000 };
  scheme_gc *gc = scheme_gc_new();
  scheme_value tree = scheme_empty_list();
  SCHEME_GC_PROTECT(gc, tree);
  CHECK(make_deep_tree(gc, DEPTH, &tree));
  scheme_gc_collect(gc);
  CHECK_EQ_INT(scheme_gc_object_count(gc), DEPTH);
  CHECK(is_deep_tree_intact(tree, DEPTH));
  SCHEME_GC_UNPROTECT(gc, tree);
  scheme_gc_free(gc);
}

/* A chain of n pinned vectors, each holding a list of k and the next. */
static void make_pinned_chain(scheme_gc *gc, int n, scheme_value *chain) {
  for (int i = 0; i < n; i++) {
    scheme_value v = scheme_false();
    SCHEME_GC_PROTECT(gc, v);
    CHECK(scheme__make_pinned_vector(gc, 2, *chain, &v));
    scheme_value list = scheme_empty_list();
    CHECK(make_list(gc, i, &list));
    scheme_vector_set(gc, v, 0, list);
    *chain = v;
    SCHEME_GC_UNPROTECT(gc, v);
  }
}

static bool is_pinned_chain_intact(scheme_value chain, int n) {
  for (int i = n - 1; i >= 0; i--) {
    if (!scheme_is_vector(chain) ||
        !is_list_intact(scheme_vector_ref(chain, 0), i))
      return false;
    chain = scheme_vector_ref(chain, 1);
  }
  return scheme_is_false(chain);
}

static void test_gray_overflow(void) {
  enum { N = 50 };
  static const size_t limits[] = {0, 1, 2, 7};
  for (size_t i = 0; i < sizeof(limits) / sizeof(*limits); i++) {
    scheme_gc *gc = scheme_gc_new();
    scheme_value chain = scheme_false();
    SCHEME_GC_PROTECT(gc, chain);
    make_pinned_chain(gc, N, &chain);
    scheme_value garbage = scheme_false();
    make_pinned_chain(gc, 10, &garbage);

    scheme__gc_set_gray_limit(gc, limits[i]);
    scheme_gc_collect(gc);
    CHECK_EQ_INT(scheme_gc_object_count(gc), N + N * (N - 1) / 2);
    CHECK(is_pinned_chain_intact(chain, N));

    SCHEME_GC_UNPROTECT(gc, chain);
    scheme_gc_free(gc);
  }
}

/* Every k-th of n new pairs stays in list, the others are garbage. */
static void make_sparse(scheme_gc *gc, intptr_t n, intptr_t k,
                        scheme_value *list) {
  for (intptr_t i = 0; i < n; i++) {
    scheme_value pair;
    CHECK(scheme_make_pair(gc, scheme_make_fixnum(i), *list, &pair));
    if (i % k == 0)
      *list = pair;
  }
}

static void test_compaction(void) {
  scheme_gc *gc = scheme_gc_new();
  scheme_value kept = scheme_empty_list();
  SCHEME_GC_PROTECT(gc, kept);

  /* Survivors move, and only they take room afterwards. */
  make_sparse(gc, 20000, 100, &kept);
  scheme_value before = kept;
  scheme_gc_collect(gc);
  CHECK(!scheme_is_eq(kept, before));
  CHECK_EQ_INT(scheme_gc_object_count(gc), 200);
  CHECK_EQ_INT(scheme_gc_allocated_bytes(gc), 200 * sizeof(scheme__pair));
  CHECK(is_list_intact_sparse(kept, 20000, 100));

  /* The list now lies in one piece, in order. */
  bool adjacent = true;
  for (scheme_value p = kept; scheme_is_pair(scheme_cdr(p)); p = scheme_cdr(p))
    adjacent = adjacent && scheme_cdr(p) == p + sizeof(scheme__pair);
  CHECK(adjacent);

  SCHEME_GC_UNPROTECT(gc, kept);
  scheme_gc_free(gc);
}

static void make_garbage(scheme_gc *gc, int n) {
  scheme_value garbage;
  for (int i = 0; i < n; i++)
    CHECK(scheme_make_pair(gc, scheme_true(), scheme_true(), &garbage));
}

static void test_minor_collection(void) {
  scheme_gc *gc = scheme_gc_new();
  /* Only the collections asked for here may happen. */
  scheme__gc_set_stress(gc, 0);
  scheme_value old = scheme_empty_list();
  SCHEME_GC_PROTECT(gc, old);
  CHECK(make_list(gc, 100, &old));

  /* Objects become old in their second minor collection. */
  scheme__gc_collect_minor(gc);
  CHECK(!scheme__object_of(old)->old);
  scheme__gc_collect_minor(gc);
  CHECK(scheme__object_of(old)->old);
  CHECK_EQ_INT(scheme_gc_object_count(gc), 100);

  /* Old garbage waits for a major collection, young garbage does not. */
  old = scheme_cdr(old);
  make_garbage(gc, 50);
  scheme__gc_collect_minor(gc);
  CHECK_EQ_INT(scheme_gc_object_count(gc), 100);
  CHECK(is_list_intact(old, 99));

  /* Young garbage takes no room after a minor collection. */
  size_t before = scheme_gc_allocated_bytes(gc);
  for (int i = 0; i < 10; i++) {
    make_garbage(gc, 3000);
    scheme__gc_collect_minor(gc);
    CHECK_EQ_INT(scheme_gc_allocated_bytes(gc), before);
  }

  scheme_gc_collect(gc);
  CHECK_EQ_INT(scheme_gc_object_count(gc), 99);
  CHECK(is_list_intact(old, 99));

  SCHEME_GC_UNPROTECT(gc, old);
  scheme_gc_free(gc);
}

static void test_write_barrier(void) {
  scheme_gc *gc = scheme_gc_new();
  /* Both a small and a large vector, which moves or stays. */
  scheme_value old[4];
  old[0] = old[1] = old[2] = old[3] = scheme_false();
  SCHEME_GC_PROTECT_ARRAY(gc, old);
  CHECK(scheme_make_pair(gc, scheme_false(), scheme_false(), &old[0]));
  CHECK(scheme_make_pair(gc, scheme_false(), scheme_false(), &old[1]));
  CHECK(scheme_make_vector(gc, 3, scheme_false(), &old[2]));
  CHECK(scheme_make_vector(gc, 2000, scheme_false(), &old[3]));
  scheme_gc_collect(gc);

  /* Young values stored into old objects survive minor collections. */
  scheme_value young = scheme_empty_list();
  CHECK(make_list(gc, 10, &young));
  scheme_set_car(gc, old[0], young);
  CHECK(make_list(gc, 20, &young));
  scheme_set_cdr(gc, old[1], young);
  CHECK(make_list(gc, 30, &young));
  scheme_vector_set(gc, old[2], 1, young);
  CHECK(make_list(gc, 40, &young));
  scheme_vector_set(gc, old[3], 1999, young);
  CHECK(scheme__gc_check_barriers(gc));
  scheme__gc_collect_minor(gc);
  make_garbage(gc, 1000);
  scheme__gc_collect_minor(gc);
  CHECK(is_list_intact(scheme_car(old[0]), 10));
  CHECK(is_list_intact(scheme_cdr(old[1]), 20));
  CHECK(is_list_intact(scheme_vector_ref(old[2], 1), 30));
  CHECK(is_list_intact(scheme_vector_ref(old[3], 1999), 40));
  CHECK_EQ_INT(scheme_gc_object_count(gc), 4 + 100);

  /* A store without the barrier is noticed. */
  CHECK(make_list(gc, 5, &young));
  scheme__pair_of(old[0])->car = young;
  CHECK(!scheme__gc_check_barriers(gc));
  scheme__gc_write_barrier(gc, scheme__object_of(old[0]), young);
  CHECK(scheme__gc_check_barriers(gc));
  scheme__gc_collect_minor(gc);
  CHECK(is_list_intact(scheme_car(old[0]), 5));

  /* Storing old values needs no remembering. */
  scheme_set_car(gc, old[1], old[0]);
  scheme__gc_collect_minor(gc);
  CHECK(scheme_is_eq(scheme_car(old[1]), old[0]));

  SCHEME_GC_UNPROTECT(gc, old);
  scheme_gc_free(gc);
}

static bool intern(scheme_gc *gc, const char *name, scheme_value *out) {
  return scheme_intern_utf8(gc, (const uint8_t *)name, strlen(name), out);
}

static void test_symbols_by_generation(void) {
  scheme_gc *gc = scheme_gc_new();
  scheme_value sym, again;
  CHECK(intern(gc, "first", &sym));

  /* Symbols never move and stay interned until a major collection. */
  CHECK(intern(gc, "second", &again));
  scheme__gc_collect_minor(gc);
  CHECK_EQ_INT(scheme_gc_object_count(gc), 2);
  CHECK(intern(gc, "first", &again));
  CHECK(scheme_is_eq(again, sym));
  scheme_gc_collect(gc);
  CHECK_EQ_INT(scheme_gc_object_count(gc), 0);
  scheme_gc_free(gc);
}

static void test_nursery_adapts(void) {
  enum { BASE = 64 * 1024 };
  scheme_gc *gc = scheme_gc_new();
  scheme__gc_set_nursery_size(gc, BASE);
  scheme_value kept = scheme_empty_list();
  SCHEME_GC_PROTECT(gc, kept);

  /* A growing list survives every collection, so the nursery grows. */
  CHECK(make_list(gc, 50000, &kept));
  CHECK(is_list_intact(kept, 50000));
  CHECK(scheme__gc_nursery_size(gc) == BASE * 8);

  /* Garbage lets it shrink back, though no further. */
  make_garbage(gc, 100000);
  CHECK(scheme__gc_nursery_size(gc) == BASE);
  CHECK(is_list_intact(kept, 50000));

  SCHEME_GC_UNPROTECT(gc, kept);
  scheme_gc_free(gc);
}

static void test_pinned_objects(void) {
  enum { LARGE = 5000 };
  scheme_gc *gc = scheme_gc_new();
  scheme_value large = scheme_false(), young = scheme_empty_list();
  SCHEME_GC_PROTECT(gc, large);
  SCHEME_GC_PROTECT(gc, young);

  /* A large vector stays where it is, and keeps young values alive. */
  CHECK(scheme_make_vector(gc, LARGE, scheme_false(), &large));
  scheme_value before = large;
  CHECK(make_list(gc, 100, &young));
  scheme_vector_set(gc, large, LARGE - 1, young);
  young = scheme_empty_list();
  scheme__gc_collect_minor(gc);
  make_garbage(gc, 1000);
  scheme__gc_collect_minor(gc);
  scheme_gc_collect(gc);
  CHECK(scheme_is_eq(large, before));
  CHECK(is_list_intact(scheme_vector_ref(large, LARGE - 1), 100));
  CHECK_EQ_INT(scheme_gc_object_count(gc), 101);

  /* It dies with the next major collection. */
  large = scheme_false();
  scheme__gc_collect_minor(gc);
  CHECK_EQ_INT(scheme_gc_object_count(gc), 101);
  scheme_gc_collect(gc);
  CHECK_EQ_INT(scheme_gc_object_count(gc), 0);
  CHECK_EQ_INT(scheme_gc_allocated_bytes(gc), 0);

  SCHEME_GC_UNPROTECT(gc, young);
  SCHEME_GC_UNPROTECT(gc, large);
  scheme_gc_free(gc);
}

static void test_weak_map(void) {
  scheme_gc *gc = scheme_gc_new();
  scheme_value kept = scheme_false(), dropped = scheme_false();
  SCHEME_GC_PROTECT(gc, kept);
  CHECK(make_list(gc, 3, &kept));
  CHECK(make_list(gc, 3, &dropped));
  idmap *map = idmap_new();
  CHECK(map != NULL);
  CHECK(idmap_put(map, kept, 1));
  CHECK(idmap_put(map, kept + 1, 2));
  CHECK(idmap_put(map, dropped, 3));
  scheme__gc_weak_map weak;
  scheme__gc_add_weak_map(gc, &weak, &map);

  /* Keys follow their objects, and those of dead ones go. */
  scheme_gc_collect(gc);
  uintptr_t v = 0;
  CHECK_EQ_INT(idmap_count(map), 2);
  CHECK(idmap_get(map, kept, &v) && v == 1);
  CHECK(idmap_get(map, kept + 1, &v) && v == 2);
  scheme__gc_collect_minor(gc);
  CHECK(idmap_get(map, kept, &v) && v == 1);

  scheme__gc_remove_weak_map(gc, &weak);
  idmap_free(map);
  SCHEME_GC_UNPROTECT(gc, kept);
  scheme_gc_free(gc);
}

static void test_inhibit(void) {
  scheme_gc *gc = scheme_gc_new();
  scheme__gc_set_nursery_size(gc, 64 * 1024);
  scheme_value list = scheme_empty_list();

  /* Unprotected values stay where they are while collections wait. */
  scheme__gc_inhibit(gc);
  scheme__gc_inhibit(gc);
  CHECK(make_list(gc, 20000, &list));
  scheme_gc_collect(gc);
  scheme__gc_allow(gc);
  CHECK(is_list_intact(list, 20000));
  CHECK_EQ_INT(scheme_gc_object_count(gc), 20000);
  scheme__gc_allow(gc);
  scheme_gc_collect(gc);
  CHECK_EQ_INT(scheme_gc_object_count(gc), 0);
  scheme_gc_free(gc);
}

static void test_stress(void) {
  scheme_gc *gc = scheme_gc_new();
  scheme__gc_set_stress(gc, 3);
  scheme_value list = scheme_empty_list(), tree = scheme_empty_list();
  SCHEME_GC_PROTECT(gc, list);
  SCHEME_GC_PROTECT(gc, tree);
  CHECK(make_list(gc, 1000, &list));
  CHECK(make_deep_tree(gc, 1000, &tree));
  CHECK(is_list_intact(list, 1000));
  CHECK(is_deep_tree_intact(tree, 1000));
  SCHEME_GC_UNPROTECT(gc, tree);
  SCHEME_GC_UNPROTECT(gc, list);
  scheme_gc_free(gc);
}

int main(void) {
  test_empty();
  test_pairs();
  test_unreachable_objects_are_freed();
  test_protected_objects_survive();
  test_automatic_collection();
  test_arguments_are_protected();
  test_cycles();
  test_shared_structure();
  test_deep_nesting();
  test_gray_overflow();
  test_compaction();
  test_minor_collection();
  test_write_barrier();
  test_symbols_by_generation();
  test_nursery_adapts();
  test_pinned_objects();
  test_weak_map();
  test_inhibit();
  test_stress();
  return CHECK_DONE();
}
