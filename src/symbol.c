#include "symbol.h"

#include "str.h"

#include <assert.h>
#include <string.h>

enum { INITIAL_CAPACITY = 64 };

static uint64_t rotate(uint64_t x, int bits) {
  return x << bits | x >> (64 - bits);
}

static void sip_round(uint64_t v[4]) {
  v[0] += v[1];
  v[1] = rotate(v[1], 13) ^ v[0];
  v[0] = rotate(v[0], 32);
  v[2] += v[3];
  v[3] = rotate(v[3], 16) ^ v[2];
  v[0] += v[3];
  v[3] = rotate(v[3], 21) ^ v[0];
  v[2] += v[1];
  v[1] = rotate(v[1], 17) ^ v[2];
  v[2] = rotate(v[2], 32);
}

static void sip_compress(uint64_t v[4], uint64_t m) {
  v[3] ^= m;
  sip_round(v);
  v[0] ^= m;
}

/*
 * SipHash-1-3, so that programs cannot make names of the same hash without
 * knowing the key.
 */
static size_t hash_bytes(const uint64_t key[2], const uint8_t *s, size_t len) {
  uint64_t v[4] = {key[0] ^ 0x736f6d6570736575u, key[1] ^ 0x646f72616e646f6du,
                   key[0] ^ 0x6c7967656e657261u, key[1] ^ 0x7465646279746573u};
  size_t whole = len - len % 8;
  for (size_t i = 0; i < whole; i += 8) {
    uint64_t m = 0;
    for (size_t k = 8; k-- > 0;)
      m = m << 8 | s[i + k];
    sip_compress(v, m);
  }
  uint64_t last = (uint64_t)len << 56;
  for (size_t k = 0; k < len % 8; k++)
    last |= (uint64_t)s[whole + k] << (8 * k);
  sip_compress(v, last);
  v[2] ^= 0xff;
  for (int k = 0; k < 3; k++)
    sip_round(v);
  return (size_t)(v[0] ^ v[1] ^ v[2] ^ v[3]);
}

void scheme__symbol_table_set_key(scheme__symbol_table *table,
                                  const uint64_t key[2]) {
  assert(table->count == 0);
  table->key[0] = key[0];
  table->key[1] = key[1];
}

static scheme__symbol *symbol_of(scheme_value v) {
  assert(scheme_is_symbol(v));
  return (scheme__symbol *)scheme__object_of(v);
}

/*
 * Returns the slot holding the symbol with this name, or the free slot
 * where it belongs. The table must not be full.
 */
static size_t find_slot(const scheme__symbol_table *table, size_t hash,
                        const uint8_t *name, size_t len) {
  size_t mask = table->cap - 1;
  size_t i = hash & mask;
  for (;;) {
    const scheme__symbol *sym = table->slots[i];
    /* An empty name may come without bytes, as NULL. */
    if (sym == NULL || (sym->hash == hash && sym->len == len &&
                        (len == 0 || memcmp(sym->name, name, len) == 0)))
      return i;
    i = (i + 1) & mask;
  }
}

/* Keeps the load factor at most 3/4. */
static bool ensure_room(scheme_gc *gc, scheme__symbol_table *table) {
  if (table->cap > 0 && (table->count + 1) * 4 <= table->cap * 3)
    return true;

  size_t cap = table->cap > 0 ? table->cap * 2 : INITIAL_CAPACITY;
  if (cap > SIZE_MAX / sizeof(*table->slots))
    return false;
  /* May collect, which can only remove entries from the table. */
  scheme__symbol **slots = scheme__gc_malloc(gc, cap * sizeof(*slots));
  if (slots == NULL)
    return false;
  for (size_t i = 0; i < cap; i++)
    slots[i] = NULL;

  scheme__symbol **old = table->slots;
  size_t old_cap = table->cap;
  table->slots = slots;
  table->cap = cap;
  for (size_t i = 0; i < old_cap; i++) {
    scheme__symbol *sym = old[i];
    if (sym != NULL)
      slots[find_slot(table, sym->hash, sym->name, sym->len)] = sym;
  }
  if (old != NULL)
    scheme__gc_release(gc, old, old_cap * sizeof(*old));
  return true;
}

bool scheme_intern_utf8(scheme_gc *gc, const uint8_t *name, size_t len,
                        scheme_value *out) {
  assert(unicode_is_valid_utf8(name, len));
  scheme__symbol_table *table = scheme__gc_symbols(gc);
  size_t hash = hash_bytes(table->key, name, len);

  if (table->cap > 0) {
    scheme__symbol *sym = table->slots[find_slot(table, hash, name, len)];
    if (sym != NULL) {
      *out = scheme__value_of(&sym->header);
      return true;
    }
  }

  if (!ensure_room(gc, table) || len > SIZE_MAX - sizeof(scheme__symbol))
    return false;
  scheme__symbol *sym = (scheme__symbol *)scheme_gc_allocate(
      gc, SCHEME_TYPE_SYMBOL, sizeof(*sym) + len);
  if (sym == NULL)
    return false;
  sym->header.immutable = true;
  sym->hash = hash;
  sym->len = len;
  if (len > 0)
    memcpy(sym->name, name, len);

  /* The allocation may have collected, so the slot is looked up now. */
  table->slots[find_slot(table, hash, name, len)] = sym;
  table->count++;
  *out = scheme__value_of(&sym->header);
  return true;
}

bool scheme_string_to_symbol(scheme_gc *gc, scheme_value string,
                             scheme_value *out) {
  size_t len = scheme_string_utf8_length(string);
  uint8_t *name = NULL;
  if (len > 0) {
    SCHEME_GC_PROTECT(gc, string);
    name = scheme__gc_malloc(gc, len);
    SCHEME_GC_UNPROTECT(gc, string);
    if (name == NULL)
      return false;
    scheme_string_to_utf8(string, name);
  }
  bool ok = scheme_intern_utf8(gc, name, len, out);
  if (name != NULL)
    scheme__gc_release(gc, name, len);
  return ok;
}

bool scheme_symbol_to_string(scheme_gc *gc, scheme_value symbol,
                             scheme_value *out) {
  const scheme__symbol *sym = symbol_of(symbol);
  scheme_value s;
  /* The symbol is reachable through its argument only, so protect it. */
  SCHEME_GC_PROTECT(gc, symbol);
  bool ok = scheme_make_string_utf8(gc, sym->name, sym->len, &s);
  SCHEME_GC_UNPROTECT(gc, symbol);
  if (!ok)
    return false;
  scheme_set_immutable(s);
  *out = s;
  return true;
}

const uint8_t *scheme_symbol_name_utf8(scheme_value symbol, size_t *len) {
  const scheme__symbol *sym = symbol_of(symbol);
  *len = sym->len;
  return sym->name;
}

/*
 * Empties slot i and moves later entries of the same probe sequence back,
 * so that no lookup stops early at the new gap.
 */
static void remove_slot(scheme__symbol_table *table, size_t i) {
  size_t mask = table->cap - 1;
  size_t gap = i;
  size_t j = i;
  for (;;) {
    j = (j + 1) & mask;
    scheme__symbol *sym = table->slots[j];
    if (sym == NULL)
      break;
    size_t home = sym->hash & mask;
    /* Move sym unless its home lies cyclically in (gap, j]. */
    bool stays = gap <= j ? gap < home && home <= j : gap < home || home <= j;
    if (!stays) {
      table->slots[gap] = sym;
      gap = j;
    }
  }
  table->slots[gap] = NULL;
  table->count--;
}

static bool is_dead(const scheme__symbol *sym, bool spare_old) {
  return !sym->header.marked && !(spare_old && sym->header.old);
}

void scheme__symbol_table_remove_unmarked(scheme__symbol_table *table,
                                          bool spare_old) {
  for (size_t i = 0; i < table->cap; i++) {
    /* A removal may move another dead symbol into slot i. */
    while (table->slots[i] != NULL && is_dead(table->slots[i], spare_old))
      remove_slot(table, i);
  }
}
