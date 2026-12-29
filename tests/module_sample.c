/*
 * A module for the tests, built as a shared object and into the tests
 * themselves, that uses most of the table: the library (sample).
 */
#include "scheme_module.h"

#include <stdlib.h>
#include <string.h>

static const scheme_module_api *api;

/* How many boxes were finalized, for the tests to check. */
long sample_finalized;

static void finalize_box(void *native) {
  (void)native;
  sample_finalized++;
}

static const scheme_object_type BOX = {sizeof(scheme_object_type), "box",
                                       finalize_box};
static const scheme_object_type COUNTER = {sizeof(scheme_object_type),
                                           "counter", NULL};
static const scheme_object_type MAPPER = {sizeof(scheme_object_type), "mapper",
                                          NULL};
static const scheme_object_type KIND = {sizeof(scheme_object_type),
                                        "sample-error", NULL};

static scheme_native_result add(scheme_context *cx, size_t argc, void *data) {
  (void)argc;
  (void)data;
  int64_t a, b;
  if (!api->integer_value(cx, 1, &a))
    return api->fail_argument(cx, 1);
  if (!api->integer_value(cx, 2, &b))
    return api->fail_argument(cx, 2);
  if ((b > 0 && a > INT64_MAX - b) || (b < 0 && a < INT64_MIN - b)) {
    scheme_handle both[2] = {1, 2};
    return api->fail(cx, "add: too large", 2, both);
  }
  scheme_handle sum = api->make_integer(cx, a + b);
  return sum != 0 ? api->give(cx, sum) : SCHEME_NATIVE_STOP;
}

static scheme_native_result reverse_string(scheme_context *cx, size_t argc,
                                           void *data) {
  (void)argc;
  (void)data;
  size_t len;
  const char *text = api->string_text(cx, 1, &len);
  if (text == NULL)
    return api->kind(cx, 1) == SCHEME_VALUE_STRING ? SCHEME_NATIVE_STOP
                                                   : api->fail_argument(cx, 1);
  char *reversed = malloc(len > 0 ? len : 1);
  if (reversed == NULL)
    return api->fail(cx, "reverse-string: out of memory", 0, NULL);
  /* Characters stay whole: the bytes of each go in their order. */
  size_t out = len;
  for (size_t k = 0; k < len;) {
    size_t n = 1;
    while (k + n < len && ((unsigned char)text[k + n] & 0xc0) == 0x80)
      n++;
    out -= n;
    memcpy(reversed + out, text + k, n);
    k += n;
  }
  scheme_handle s = api->make_string(cx, reversed, len);
  free(reversed);
  return s != 0 ? api->give(cx, s) : SCHEME_NATIVE_STOP;
}

static scheme_native_result counter_next(scheme_context *cx, size_t argc,
                                         void *data) {
  (void)argc;
  (void)data;
  scheme_handle state = api->native_state(cx);
  int64_t *n = api->object_native(cx, state, &COUNTER);
  if (n == NULL)
    return api->fail(cx, "counter: lost its state", 0, NULL);
  scheme_handle value = api->make_integer(cx, ++*n);
  return value != 0 ? api->give(cx, value) : SCHEME_NATIVE_STOP;
}

static scheme_native_result make_counter(scheme_context *cx, size_t argc,
                                         void *data) {
  (void)argc;
  (void)data;
  scheme_handle state = api->make_object(cx, &COUNTER, 0, sizeof(int64_t));
  scheme_handle proc =
      state != 0
          ? api->make_procedure(cx, "counter", 0, 0, counter_next, NULL, state)
          : 0;
  return proc != 0 ? api->give(cx, proc) : SCHEME_NATIVE_STOP;
}

/* Mapping calls the procedure through call(), never nested in C. */
enum { M_PROC, M_REST, M_DONE, M_SLOTS };

static scheme_native_result map_resume(scheme_context *cx, size_t argc,
                                       void *data);

static scheme_native_result map_step(scheme_context *cx, scheme_handle state) {
  scheme_handle rest = api->slot_ref(cx, state, &MAPPER, M_REST);
  if (rest == 0)
    return api->fail(cx, "sample-map: lost its state", 0, NULL);
  if (api->kind(cx, rest) == SCHEME_VALUE_PAIR) {
    scheme_handle item = api->car(cx, rest), next = api->cdr(cx, rest);
    scheme_handle proc = api->slot_ref(cx, state, &MAPPER, M_PROC);
    if (item == 0 || next == 0 || proc == 0 ||
        !api->slot_set(cx, state, &MAPPER, M_REST, next))
      return SCHEME_NATIVE_STOP;
    return api->call(cx, proc, 1, &item, map_resume, NULL, state);
  }
  /* The results were collected in reverse; each step releases its handles. */
  scheme_handle done = api->slot_ref(cx, state, &MAPPER, M_DONE);
  scheme_handle result = api->constant(cx, SCHEME_CONSTANT_NULL);
  if (done == 0 || result == 0)
    return SCHEME_NATIVE_STOP;
  size_t mark = api->mark(cx);
  while (api->kind(cx, done) == SCHEME_VALUE_PAIR) {
    scheme_handle item = api->car(cx, done), next = api->cdr(cx, done);
    scheme_handle cell = item != 0 ? api->cons(cx, item, result) : 0;
    if (next == 0 || cell == 0)
      return SCHEME_NATIVE_STOP;
    api->assign(cx, result, cell);
    api->assign(cx, done, next);
    api->release(cx, mark);
  }
  return api->give(cx, result);
}

static scheme_native_result map_resume(scheme_context *cx, size_t argc,
                                       void *data) {
  (void)data;
  if (argc != 2)
    return api->fail(cx, "sample-map: expected one value", 0, NULL);
  scheme_handle done = api->slot_ref(cx, 1, &MAPPER, M_DONE);
  scheme_handle cell = done != 0 ? api->cons(cx, 2, done) : 0;
  if (cell == 0 || !api->slot_set(cx, 1, &MAPPER, M_DONE, cell))
    return SCHEME_NATIVE_STOP;
  return map_step(cx, 1);
}

static scheme_native_result sample_map(scheme_context *cx, size_t argc,
                                       void *data) {
  (void)argc;
  (void)data;
  if (api->kind(cx, 1) != SCHEME_VALUE_PROCEDURE)
    return api->fail_argument(cx, 1);
  scheme_handle state = api->make_object(cx, &MAPPER, M_SLOTS, 0);
  scheme_handle null = api->constant(cx, SCHEME_CONSTANT_NULL);
  if (state == 0 || null == 0)
    return SCHEME_NATIVE_STOP;
  api->slot_set(cx, state, &MAPPER, M_PROC, 1);
  api->slot_set(cx, state, &MAPPER, M_REST, 2);
  api->slot_set(cx, state, &MAPPER, M_DONE, null);
  return map_step(cx, state);
}

static scheme_native_result sample_fail(scheme_context *cx, size_t argc,
                                        void *data) {
  (void)data;
  const char *message = api->string_text(cx, 1, NULL);
  if (message == NULL)
    return api->fail_argument(cx, 1);
  scheme_handle irritants[8];
  size_t count = 0;
  for (size_t k = 2; k <= argc && count < 8; k++)
    irritants[count++] = (scheme_handle)k;
  scheme_handle kind = api->module_state(cx);
  return api->fail_kind(cx, kind, message, count, irritants);
}

static scheme_native_result sample_error_p(scheme_context *cx, size_t argc,
                                           void *data) {
  (void)argc;
  (void)data;
  scheme_handle kind = api->error_kind(cx, 1);
  scheme_handle mine = api->module_state(cx);
  bool is = kind != 0 && api->eq(cx, kind, mine);
  return api->give(
      cx, api->constant(cx, is ? SCHEME_CONSTANT_TRUE : SCHEME_CONSTANT_FALSE));
}

static scheme_native_result box(scheme_context *cx, size_t argc, void *data) {
  (void)argc;
  (void)data;
  scheme_handle b = api->make_object(cx, &BOX, 1, 16);
  if (b == 0 || !api->slot_set(cx, b, &BOX, 0, 1))
    return SCHEME_NATIVE_STOP;
  return api->give(cx, b);
}

static scheme_native_result unbox(scheme_context *cx, size_t argc, void *data) {
  (void)argc;
  (void)data;
  scheme_handle v = api->slot_ref(cx, 1, &BOX, 0);
  return v != 0 ? api->give(cx, v) : api->fail_argument(cx, 1);
}

static scheme_native_result box_p(scheme_context *cx, size_t argc, void *data) {
  (void)argc;
  (void)data;
  return api->give(cx, api->constant(cx, api->is_object(cx, 1, &BOX)
                                             ? SCHEME_CONSTANT_TRUE
                                             : SCHEME_CONSTANT_FALSE));
}

static bool is_letter(uint32_t c) {
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

static scheme_native_result read_word(scheme_context *cx, size_t argc,
                                      void *data) {
  (void)data;
  scheme_handle port = argc > 0 ? 1 : api->current_input(cx);
  char word[64];
  size_t len = 0;
  uint32_t c;
  scheme_read_status s;
  while ((s = api->peek_char(cx, port, &c)) == SCHEME_READ_CHAR && c == ' ')
    api->read_char(cx, port, &c);
  while ((s = api->peek_char(cx, port, &c)) == SCHEME_READ_CHAR &&
         is_letter(c)) {
    if (len == sizeof(word))
      return api->fail(cx, "read-word: word too long", 0, NULL);
    word[len++] = (char)c;
    api->read_char(cx, port, &c);
  }
  if (s == SCHEME_READ_FAILED)
    return api->fail_argument(cx, 1);
  if (len == 0 && s == SCHEME_READ_EOF)
    return api->give(cx, api->constant(cx, SCHEME_CONSTANT_EOF));
  scheme_handle w = api->make_string(cx, word, len);
  return w != 0 ? api->give(cx, w) : SCHEME_NATIVE_STOP;
}

static scheme_native_result write_text(scheme_context *cx, size_t argc,
                                       void *data) {
  (void)argc;
  (void)data;
  size_t len;
  const char *text = api->string_text(cx, 2, &len);
  if (text == NULL)
    return api->fail_argument(cx, 2);
  if (!api->write_text(cx, 1, text, len))
    return api->fail_argument(cx, 1);
  return SCHEME_NATIVE_RETURN;
}

static scheme_native_result spin(scheme_context *cx, size_t argc, void *data) {
  (void)argc;
  (void)data;
  int64_t n;
  if (!api->integer_value(cx, 1, &n) || n < 0)
    return api->fail_argument(cx, 1);
  for (int64_t k = 0; k < n; k++)
    if (!api->work(cx, 1))
      return SCHEME_NATIVE_STOP;
  return api->give(cx, 1);
}

static scheme_native_result sample_apply(scheme_context *cx, size_t argc,
                                         void *data) {
  (void)data;
  scheme_handle args[8];
  size_t count = 0;
  for (size_t k = 2; k <= argc && count < 8; k++)
    args[count++] = (scheme_handle)k;
  return api->tail_call(cx, 1, count, args);
}

static scheme_native_result two_values(scheme_context *cx, size_t argc,
                                       void *data) {
  (void)argc;
  (void)data;
  scheme_handle both[2] = {1, 2};
  return api->give_values(cx, 2, both);
}

static scheme_native_result hash(scheme_context *cx, size_t argc, void *data) {
  (void)argc;
  (void)data;
  const char *how = api->symbol_name(cx, 2, NULL);
  if (how == NULL)
    return api->fail_argument(cx, 2);
  uint64_t h;
  bool stable = true;
  if (strcmp(how, "eq") == 0)
    h = api->hash_eq(cx, 1, &stable);
  else if (strcmp(how, "eqv") == 0)
    h = api->hash_eqv(cx, 1, &stable);
  else if (strcmp(how, "equal") == 0)
    h = api->hash_equal(cx, 1);
  else if (strcmp(how, "string") == 0 || strcmp(how, "string-ci") == 0)
    h = api->hash_string(cx, 1, how[6] != '\0');
  else
    return api->fail_argument(cx, 2);
  scheme_handle result[2] = {
      api->make_integer(cx, (int64_t)(h >> 34)),
      api->constant(cx, stable ? SCHEME_CONSTANT_TRUE : SCHEME_CONSTANT_FALSE)};
  if (result[0] == 0 || result[1] == 0)
    return SCHEME_NATIVE_STOP;
  return api->give_values(cx, 2, result);
}

static scheme_native_result moves(scheme_context *cx, size_t argc, void *data) {
  (void)argc;
  (void)data;
  scheme_handle n =
      api->make_integer(cx, (int64_t)(api->moves(cx) & 0x3fffffff));
  return n != 0 ? api->give(cx, n) : SCHEME_NATIVE_STOP;
}

static scheme_native_result major_moves(scheme_context *cx, size_t argc,
                                        void *data) {
  (void)argc;
  (void)data;
  scheme_handle n =
      api->make_integer(cx, (int64_t)(api->major_moves(cx) & 0x3fffffff));
  return n != 0 ? api->give(cx, n) : SCHEME_NATIVE_STOP;
}

/* When the collector may change the identity hash of the argument. */
static scheme_native_result life(scheme_context *cx, size_t argc, void *data) {
  (void)argc;
  (void)data;
  static const char *const NAMES[] = {"stable", "major", "any"};
  scheme_hash_life l;
  bool stable;
  uint64_t h = api->identity_hash(cx, 1, false, &l);
  if (h != api->hash_eq(cx, 1, &stable) || stable != (l == SCHEME_HASH_STABLE))
    return api->fail(cx, "disagrees with hash_eq", 0, NULL);
  return api->give(cx, api->intern(cx, NAMES[l], strlen(NAMES[l])));
}

static scheme_native_result mistake(scheme_context *cx, size_t argc,
                                    void *data) {
  (void)argc;
  (void)data;
  api->car(cx, 999);
  return SCHEME_NATIVE_RETURN;
}

/* Changes its mind: only the last result counts. */
static scheme_native_result late_fail(scheme_context *cx, size_t argc,
                                      void *data) {
  (void)argc;
  (void)data;
  size_t mark = api->mark(cx);
  api->give(cx, api->copy(cx, 1));
  api->release(cx, mark);
  return api->fail_argument(cx, 1);
}

static scheme_native_result stop(scheme_context *cx, size_t argc, void *data) {
  (void)cx;
  (void)argc;
  (void)data;
  return SCHEME_NATIVE_STOP;
}

static scheme_native_result allowed_p(scheme_context *cx, size_t argc,
                                      void *data) {
  (void)argc;
  (void)data;
  return api->give(cx, api->constant(cx, api->allowed(cx, 1)
                                             ? SCHEME_CONSTANT_TRUE
                                             : SCHEME_CONSTANT_FALSE));
}

static scheme_native_result parse(scheme_context *cx, size_t argc, void *data) {
  (void)argc;
  (void)data;
  size_t len;
  const char *text = api->string_text(cx, 1, &len);
  if (text == NULL)
    return api->fail_argument(cx, 1);
  scheme_handle n = api->parse_number(cx, text, len, 10);
  return n != 0 ? api->give(cx, n) : SCHEME_NATIVE_STOP;
}

static scheme_native_result number_text(scheme_context *cx, size_t argc,
                                        void *data) {
  (void)argc;
  (void)data;
  int64_t radix;
  if (!api->integer_value(cx, 2, &radix))
    return api->fail_argument(cx, 2);
  size_t len;
  const char *text = api->number_text(cx, 1, (int)radix, &len);
  if (text == NULL)
    return api->kind(cx, 1) == SCHEME_VALUE_EXACT_INTEGER ||
                   api->kind(cx, 1) == SCHEME_VALUE_NUMBER
               ? SCHEME_NATIVE_STOP
               : api->fail_argument(cx, 1);
  scheme_handle s = api->make_string(cx, text, len);
  return s != 0 ? api->give(cx, s) : SCHEME_NATIVE_STOP;
}

static scheme_native_result byte_sum(scheme_context *cx, size_t argc,
                                     void *data) {
  (void)argc;
  (void)data;
  if (api->kind(cx, 1) != SCHEME_VALUE_BYTEVECTOR)
    return api->fail_argument(cx, 1);
  size_t n = api->bytevector_length(cx, 1);
  int64_t sum = 0;
  for (size_t k = 0; k < n; k++) {
    uint8_t byte;
    api->bytevector_copy(cx, 1, k, 1, &byte);
    sum += byte;
  }
  scheme_handle s = api->make_integer(cx, sum);
  return s != 0 ? api->give(cx, s) : SCHEME_NATIVE_STOP;
}

static scheme_native_result sample_equal(scheme_context *cx, size_t argc,
                                         void *data) {
  (void)argc;
  (void)data;
  bool failed;
  bool equal = api->equal(cx, 1, 2, &failed);
  if (failed)
    return SCHEME_NATIVE_STOP;
  return api->give(cx, api->constant(cx, equal ? SCHEME_CONSTANT_TRUE
                                               : SCHEME_CONSTANT_FALSE));
}

static scheme_native_result vector_fill(scheme_context *cx, size_t argc,
                                        void *data) {
  (void)argc;
  (void)data;
  int64_t n;
  if (!api->integer_value(cx, 1, &n) || n < 0 || n > 1 << 20)
    return api->fail_argument(cx, 1);
  scheme_handle v = api->make_vector(cx, (size_t)n, 0);
  if (v == 0)
    return SCHEME_NATIVE_STOP;
  size_t mark = api->mark(cx);
  for (int64_t k = 0; k < n; k++) {
    scheme_handle s = api->make_string(cx, "x", 1);
    if (s == 0 || !api->vector_set(cx, v, (size_t)k, s))
      return SCHEME_NATIVE_STOP;
    api->release(cx, mark);
  }
  return api->give(cx, v);
}

static const struct {
  const char *name;
  size_t min_args, max_args;
  scheme_native_fn *fn;
} NATIVES[] = {
    {"add", 2, 2, add},
    {"reverse-string", 1, 1, reverse_string},
    {"make-counter", 0, 0, make_counter},
    {"sample-map", 2, 2, sample_map},
    {"sample-fail", 1, SIZE_MAX, sample_fail},
    {"sample-error?", 1, 1, sample_error_p},
    {"box", 1, 1, box},
    {"unbox", 1, 1, unbox},
    {"box?", 1, 1, box_p},
    {"read-word", 0, 1, read_word},
    {"write-text", 2, 2, write_text},
    {"spin", 1, 1, spin},
    {"sample-apply", 1, SIZE_MAX, sample_apply},
    {"two-values", 2, 2, two_values},
    {"hash", 2, 2, hash},
    {"moves", 0, 0, moves},
    {"major-moves", 0, 0, major_moves},
    {"life", 1, 1, life},
    {"mistake", 0, 0, mistake},
    {"late-fail", 1, 1, late_fail},
    {"stop", 0, 0, stop},
    {"allowed?", 0, 0, allowed_p},
    {"parse", 1, 1, parse},
    {"number-text", 2, 2, number_text},
    {"byte-sum", 1, 1, byte_sum},
    {"sample-equal?", 2, 2, sample_equal},
    {"vector-fill", 1, 1, vector_fill},
};

static const char SOURCE[] =
    "(define-library (sample)"
    "  (import (scheme base) (native))"
    "  (export add reverse-string make-counter sample-map sample-fail"
    "          sample-error? box unbox box? read-word write-text spin"
    "          sample-apply two-values hash moves major-moves life mistake"
    "          late-fail stop"
    "          allowed?"
    "          parse number-text byte-sum sample-equal? vector-fill twice)"
    "  (begin (define (twice x) (add x x))))";

static scheme_native_result init(scheme_context *cx,
                                 const scheme_module_api *table) {
  api = table;
  scheme_handle kind = api->make_object(cx, &KIND, 0, 0);
  if (kind == 0)
    return SCHEME_NATIVE_STOP;
  api->set_module_state(cx, kind);
  size_t mark = api->mark(cx);
  for (size_t k = 0; k < sizeof(NATIVES) / sizeof(*NATIVES); k++) {
    scheme_handle proc =
        api->make_procedure(cx, NATIVES[k].name, NATIVES[k].min_args,
                            NATIVES[k].max_args, NATIVES[k].fn, NULL, 0);
    if (proc == 0 || !api->define(cx, NATIVES[k].name, proc))
      return SCHEME_NATIVE_STOP;
    api->release(cx, mark);
  }
  if (!api->evaluate(cx, SOURCE, sizeof(SOURCE) - 1))
    return SCHEME_NATIVE_STOP;
  return SCHEME_NATIVE_RETURN;
}

static const scheme_module SAMPLE = {SCHEME_MODULE_MAJOR, SCHEME_MODULE_MINOR,
                                     "sample", init};

const scheme_module *scheme_module_entry(void) { return &SAMPLE; }
