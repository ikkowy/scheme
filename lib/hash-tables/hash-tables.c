/*
 * Hash tables as SRFI 125 and SRFI 69 describe them, on comparators as
 * SRFI 128 does: the natives that hash, which hash-tables.scm builds the
 * libraries on.
 */
#include "hash-tables.h"

#include "scheme_module.h"

extern const unsigned char hash_tables_source[];
extern const size_t hash_tables_source_size;

static const scheme_module_api *api;

/* Hashes are kept to fixnums. */
#define HASH_MASK ((UINT64_C(1) << 60) - 1)

static scheme_native_result give_hash(scheme_context *cx, uint64_t h) {
  return api->give(cx, api->make_integer(cx, (int64_t)(h & HASH_MASK)));
}

/* Codes of keys that only major collections move start here. */
#define OLD_BASE (INT64_C(1) << 60)

/*
 * (%identity-hash obj eqv?): a hash agreeing with eq?, or eqv? if asked;
 * OLD_BASE plus it if major collections may change it by moving obj, or
 * -1 minus it if any may.
 */
static scheme_native_result identity_hash(scheme_context *cx, size_t argc,
                                          void *data) {
  (void)argc;
  (void)data;
  scheme_hash_life life;
  uint64_t h = api->identity_hash(cx, 1, api->is_true(cx, 2), &life);
  int64_t n = (int64_t)(h & HASH_MASK);
  int64_t code = life == SCHEME_HASH_STABLE  ? n
                 : life == SCHEME_HASH_MAJOR ? OLD_BASE + n
                                             : -1 - n;
  return api->give(cx, api->make_integer(cx, code));
}

/* (%moves): changes when the collector may have moved objects. */
static scheme_native_result moves(scheme_context *cx, size_t argc, void *data) {
  (void)argc;
  (void)data;
  return give_hash(cx, api->moves(cx));
}

/* (%major-moves): changes when the collector may have moved old objects. */
static scheme_native_result major_moves(scheme_context *cx, size_t argc,
                                        void *data) {
  (void)argc;
  (void)data;
  return give_hash(cx, api->major_moves(cx));
}

/* (%equal-hash obj): a hash agreeing with equal?. */
static scheme_native_result equal_hash(scheme_context *cx, size_t argc,
                                       void *data) {
  (void)argc;
  (void)data;
  return give_hash(cx, api->hash_equal(cx, 1));
}

/* (%string-hash string fold?): agreeing with string=? or string-ci=?. */
static scheme_native_result string_hash(scheme_context *cx, size_t argc,
                                        void *data) {
  (void)argc;
  (void)data;
  if (api->kind(cx, 1) != SCHEME_VALUE_STRING)
    return api->fail_argument(cx, 1);
  return give_hash(cx, api->hash_string(cx, 1, api->is_true(cx, 2)));
}

static const struct {
  const char *name;
  size_t min_args, max_args;
  scheme_native_fn *fn;
} NATIVES[] = {
    {"%identity-hash", 2, 2, identity_hash}, {"%moves", 0, 0, moves},
    {"%major-moves", 0, 0, major_moves},     {"%equal-hash", 1, 1, equal_hash},
    {"%string-hash", 2, 2, string_hash},
};

static scheme_native_result init(scheme_context *cx,
                                 const scheme_module_api *table) {
  api = table;
  size_t mark = api->mark(cx);
  for (size_t k = 0; k < sizeof(NATIVES) / sizeof(*NATIVES); k++) {
    scheme_handle proc =
        api->make_procedure(cx, NATIVES[k].name, NATIVES[k].min_args,
                            NATIVES[k].max_args, NATIVES[k].fn, NULL, 0);
    if (proc == 0 || !api->define(cx, NATIVES[k].name, proc))
      return SCHEME_NATIVE_STOP;
    api->release(cx, mark);
  }
  if (!api->evaluate(cx, (const char *)hash_tables_source,
                     hash_tables_source_size))
    return SCHEME_NATIVE_STOP;
  return SCHEME_NATIVE_RETURN;
}

static const scheme_module MODULE = {SCHEME_MODULE_MAJOR, SCHEME_MODULE_MINOR,
                                     "hash-tables", init};

const scheme_module *scheme_hash_tables(void) { return &MODULE; }

#ifdef SCHEME_MODULE_SHARED
const scheme_module *scheme_module_entry(void) { return &MODULE; }
#endif
