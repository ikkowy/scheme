#include "check.h"
#include "str.h"
#include "symbol.h"

#include <stdio.h>
#include <stdlib.h>

static scheme_value intern(scheme_gc *gc, const char *name) {
  scheme_value sym = scheme_false();
  CHECK(scheme_intern_utf8(gc, (const uint8_t *)name, strlen(name), &sym));
  return sym;
}

static void check_name(scheme_value sym, const char *expected) {
  size_t len;
  const uint8_t *name = scheme_symbol_name_utf8(sym, &len);
  CHECK_EQ_BYTES(name, len, expected);
}

static void test_interning(void) {
  scheme_gc *gc = scheme_gc_new();
  scheme_value a = intern(gc, "lambda");
  CHECK(scheme_is_symbol(a));
  CHECK_EQ_INT(scheme_type_of(a), SCHEME_TYPE_SYMBOL);
  CHECK(scheme_is_immutable(a));
  check_name(a, "lambda");

  CHECK(scheme_is_eq(intern(gc, "lambda"), a));
  CHECK(!scheme_is_eq(intern(gc, "Lambda"), a));
  CHECK(!scheme_is_eq(intern(gc, "lambd"), a));
  CHECK(!scheme_is_eq(intern(gc, "lambdas"), a));
  CHECK_EQ_INT(scheme_gc_object_count(gc), 4);

  scheme_value empty = intern(gc, "");
  check_name(empty, "");
  CHECK(scheme_is_eq(intern(gc, ""), empty));

  scheme_value lambda = intern(gc, "λ");
  check_name(lambda, "λ");
  CHECK(scheme_is_eq(intern(gc, "λ"), lambda));

  /* Names are not normalized. */
  CHECK(!scheme_is_eq(intern(gc, "caf\xC3\xA9"), intern(gc, "cafe\xCC\x81")));

  /* A NUL byte is part of the name. */
  scheme_value nul = scheme_false();
  CHECK(scheme_intern_utf8(gc, (const uint8_t *)"a\0b", 3, &nul));
  CHECK(!scheme_is_eq(nul, intern(gc, "a")));
  size_t len;
  scheme_symbol_name_utf8(nul, &len);
  CHECK_EQ_INT(len, 3);

  CHECK(!scheme_is_symbol(scheme_false()));
  CHECK(!scheme_is_symbol(scheme_make_fixnum(1)));
  scheme_gc_free(gc);
}

static size_t hash_of(scheme_value sym) {
  return ((const scheme__symbol *)scheme__object_of(sym))->hash;
}

static void test_hash_key(void) {
  scheme_gc *plain = scheme_gc_new();
  scheme_gc *keyed = scheme_gc_new();
  const uint64_t key[2] = {0x0706050403020100u, 0x0f0e0d0c0b0a0908u};
  scheme__symbol_table_set_key(scheme__gc_symbols(keyed), key);
  /* SipHash-1-3 of the bytes 0 to 14 under the key of bytes 0 to 15. */
  scheme_value sym = scheme_false();
  const uint8_t bytes[15] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14};
  CHECK(scheme_intern_utf8(keyed, bytes, sizeof(bytes), &sym));
  if (sizeof(size_t) == sizeof(uint64_t))
    CHECK(hash_of(sym) == (size_t)0xd320d86d2a519956u);

  CHECK(hash_of(intern(plain, "lambda")) != hash_of(intern(keyed, "lambda")));
  CHECK(scheme_is_eq(intern(keyed, "lambda"), intern(keyed, "lambda")));
  char name[16];
  for (int k = 0; k < 1000; k++) {
    snprintf(name, sizeof(name), "name%d", k);
    intern(keyed, name);
  }
  for (int k = 0; k < 1000; k++) {
    snprintf(name, sizeof(name), "name%d", k);
    scheme_value again = intern(keyed, name);
    check_name(again, name);
  }
  scheme_gc_free(keyed);
  scheme_gc_free(plain);
}

static void test_conversion(void) {
  scheme_gc *gc = scheme_gc_new();
  scheme_value s = scheme_false();
  CHECK(scheme_make_string_utf8(gc, (const uint8_t *)"aλ", 3, &s));

  scheme_value sym = scheme_false();
  CHECK(scheme_string_to_symbol(gc, s, &sym));
  CHECK(scheme_is_eq(sym, intern(gc, "aλ")));

  scheme_value name = scheme_false();
  CHECK(scheme_symbol_to_string(gc, sym, &name));
  CHECK(scheme_is_string(name));
  CHECK(scheme_is_immutable(name));
  CHECK_EQ_INT(scheme_string_length(name), 2);
  CHECK_EQ_INT(scheme_string_ref(name, 1), 0x3BB);
  CHECK(!scheme_is_eq(name, s));

  scheme_value empty_string = scheme_false(), empty = scheme_false();
  CHECK(scheme_make_string(gc, 0, ' ', &empty_string));
  CHECK(scheme_string_to_symbol(gc, empty_string, &empty));
  CHECK(scheme_is_eq(empty, intern(gc, "")));
  scheme_gc_free(gc);
}

static void test_unreferenced_symbols_are_removed(void) {
  scheme_gc *gc = scheme_gc_new();
  scheme_value keep = intern(gc, "keep");
  SCHEME_GC_PROTECT(gc, keep);
  intern(gc, "drop");
  CHECK_EQ_INT(scheme_gc_object_count(gc), 2);

  scheme_gc_collect(gc);
  CHECK_EQ_INT(scheme_gc_object_count(gc), 1);
  CHECK(scheme_is_eq(intern(gc, "keep"), keep));
  CHECK_EQ_INT(scheme_gc_object_count(gc), 1);

  scheme_value drop = intern(gc, "drop");
  check_name(drop, "drop");
  CHECK_EQ_INT(scheme_gc_object_count(gc), 2);

  SCHEME_GC_UNPROTECT(gc, keep);
  scheme_gc_collect(gc);
  CHECK_EQ_INT(scheme_gc_object_count(gc), 0);
  CHECK_EQ_INT(scheme_gc_allocated_bytes(gc) > 0, 1); /* the table */
  scheme_gc_free(gc);
}

/*
 * Many symbols force the table to grow and collections to run while
 * interning. Every third symbol is kept in a list; the others are removed,
 * which moves entries around in the table.
 */
static void test_many_symbols(void) {
  enum { COUNT = 30000 };
  scheme_gc *gc = scheme_gc_new();
  scheme_value kept = scheme_empty_list();
  SCHEME_GC_PROTECT(gc, kept);
  char name[32];

  for (int i = 0; i < COUNT; i++) {
    snprintf(name, sizeof(name), "symbol-%d", i);
    scheme_value sym = intern(gc, name);
    if (i % 3 == 0)
      CHECK(scheme_make_pair(gc, sym, kept, &kept));
  }
  scheme_gc_collect(gc);
  CHECK_EQ_INT(scheme_gc_object_count(gc), COUNT / 3 * 2);

  /* The list holds the kept symbols in reverse order. */
  scheme_value list = kept;
  for (int i = COUNT - 3; i >= 0; i -= 3) {
    snprintf(name, sizeof(name), "symbol-%d", i);
    CHECK(scheme_is_eq(intern(gc, name), scheme_car(list)));
    check_name(scheme_car(list), name);
    list = scheme_cdr(list);
  }
  CHECK(scheme_is_empty_list(list));
  CHECK_EQ_INT(scheme_gc_object_count(gc), COUNT / 3 * 2);

  /* Removed symbols are created anew. */
  snprintf(name, sizeof(name), "symbol-%d", 1);
  check_name(intern(gc, name), name);
  CHECK_EQ_INT(scheme_gc_object_count(gc), COUNT / 3 * 2 + 1);

  SCHEME_GC_UNPROTECT(gc, kept);
  scheme_gc_free(gc);
}

/* The symbol is held in an unprotected local while its string is built. */
static void test_symbol_to_string_protects_symbol(void) {
  scheme_gc *gc = scheme_gc_new();
  char name[64];
  for (int i = 0; i < 20000; i++) {
    snprintf(name, sizeof(name), "a-rather-long-symbol-name-%d", i);
    scheme_value sym = intern(gc, name);
    scheme_value s = scheme_false();
    CHECK(scheme_symbol_to_string(gc, sym, &s));
    check_name(sym, name);
  }
  scheme_gc_free(gc);
}

/* Deterministic pseudo-random numbers for reproducible tests. */
static uint32_t next_random(uint32_t *state) {
  *state = *state * 1103515245u + 12345u;
  return *state >> 8;
}

static void insert_probing(scheme__symbol_table *table, scheme__symbol *sym) {
  size_t i = sym->hash & (table->cap - 1);
  while (table->slots[i] != NULL)
    i = (i + 1) & (table->cap - 1);
  table->slots[i] = sym;
  table->count++;
}

static bool is_findable(const scheme__symbol_table *table,
                        const scheme__symbol *sym) {
  size_t i = sym->hash & (table->cap - 1);
  while (table->slots[i] != NULL) {
    if (table->slots[i] == sym)
      return true;
    i = (i + 1) & (table->cap - 1);
  }
  return false;
}

/*
 * Fills small tables with chosen hashes, so that probe sequences collide
 * and wrap around the end, then removes random entries.
 */
static void test_removal_keeps_entries_findable(void) {
  enum { CAP = 8, TRIALS = 20000 };
  uint32_t state = 1;
  scheme__symbol *pool[CAP];
  scheme__symbol *slots[CAP];
  for (size_t i = 0; i < CAP; i++)
    pool[i] = calloc(1, sizeof(scheme__symbol));

  for (int trial = 0; trial < TRIALS; trial++) {
    scheme__symbol_table table = {slots, CAP, 0, {0, 0}};
    for (size_t i = 0; i < CAP; i++)
      slots[i] = NULL;
    size_t n = next_random(&state) % CAP; /* leaves a free slot */
    size_t marked = 0;
    for (size_t i = 0; i < n; i++) {
      pool[i]->hash = next_random(&state);
      pool[i]->header.marked = next_random(&state) % 2 == 0;
      marked += pool[i]->header.marked;
      insert_probing(&table, pool[i]);
    }

    scheme__symbol_table_remove_unmarked(&table, false);
    CHECK_EQ_INT(table.count, marked);
    for (size_t i = 0; i < n; i++)
      CHECK(is_findable(&table, pool[i]) == pool[i]->header.marked);
  }

  for (size_t i = 0; i < CAP; i++)
    free(pool[i]);
}

int main(void) {
  test_interning();
  test_hash_key();
  test_conversion();
  test_unreferenced_symbols_are_removed();
  test_many_symbols();
  test_symbol_to_string_protects_symbol();
  test_removal_keeps_entries_findable();
  return CHECK_DONE();
}
