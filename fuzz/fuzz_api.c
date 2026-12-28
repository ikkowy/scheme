/*
 * Calls the procedures that programs see with arguments the input picks
 * among values that tend to break things: wrong types, circular lists,
 * huge numbers, closed ports, continuations, environments and what earlier
 * calls returned. Each call is an evaluation of its own in an instance
 * with limits, which must end as the API allows and leave the instance
 * usable. The calls run a few times over, and after the first times the
 * instance must hold no more after each time than before. The procedures
 * of the sample module of the tests take part, too. Set SCHEME_FUZZ_SHOW
 * to print the calls and how they ended.
 */
#include "environment.h"
#include "module.h"
#include "procedure.h"
#include "reader.h"
#include "scheme.h"
#include "symbol.h"
#include "vm.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
  MAX_CALLS = 16,
  MAX_ARGS = 4,
  /* Where calls keep what they return, for later calls to pass on. */
  SLOTS = 8,
  ROUNDS = 4,
  /* Rounds that may leave tables and the stack grown. */
  WARMUP = 2,
  STEPS = 20000,
  OUTPUT_LIMIT = 4096,
  MEMORY = 1 << 20,
  MEMORY_STEP = 256 << 10,
  MEMORY_STEPS = 8,
  MAX_TEXT = 1024
};

/* Values that tend to break things, as expressions. */
static const char *const POOL[] = {
    "0",
    "-1",
    "1.5",
    "+nan.0",
    "-inf.0",
    "1/3",
    "(expt 2 200)",
    "4611686018427387903",
    "-4611686018427387904",
    "100000",
    "#\\a",
    "#\\x0",
    "\"\"",
    "\"abc\"",
    "(make-string 2 #\\x3bb)",
    "'sym",
    "(string->symbol \"\")",
    "'()",
    "(list 1 2 3)",
    "'(a . b)",
    "(let ((l (list 1 2))) (set-cdr! (cdr l) l) l)",
    "(vector)",
    "(vector 1 'a \"s\")",
    "(let ((v (vector 1))) (vector-set! v 0 v) v)",
    "#u8()",
    "(bytevector 1 2 255)",
    "#t",
    "#f",
    "(if #f #f)",
    "(eof-object)",
    "car",
    "vector-ref",
    "(lambda args args)",
    "(lambda (x) (x x))",
    "(call/cc (lambda (k) k))",
    "(make-parameter 1)",
    "(open-input-string \"(1 . 2) x\")",
    "(open-output-string)",
    "(let ((p (open-input-string \"\"))) (close-port p) p)",
    "(open-input-bytevector #u8(1 2))",
    "(interaction-environment)",
    "(guard (e (#t e)) (error \"message\" 1 2))",
    "(guard (e (#t e)) (read (open-input-string \")\")))",
    "''x",
    "'(define keep! 1)",
    "'(lambda (x) x)",
    "'#(1 #(2))",
    "(make-point 1 2)",
    "point-x",
};

enum { POOL_SIZE = sizeof(POOL) / sizeof(*POOL) };

const scheme_module *scheme_module_entry(void);

/* Defines what the calls use, again before each round. */
static const char SETUP[] = "(import (sample))"
                            " (define r (make-vector 8 #f))"
                            " (define (keep! k thunk)"
                            "   (vector-set! r k"
                            "     (guard (e (#t e))"
                            "       (call-with-values thunk"
                            "         (lambda vs (if (and (pair? vs) (null? "
                            "(cdr vs))) (car vs) vs))))))"
                            " (define-record-type point (make-point x y) point?"
                            "   (x point-x set-point-x!))";

/* The names of the procedures programs see, sorted. */
static char **names;
static size_t name_count;

static int compare_names(const void *a, const void *b) {
  return strcmp(*(char *const *)a, *(char *const *)b);
}

/*
 * Lists the procedures in the environment of a fresh machine, with those
 * of the sample module imported.
 */
static void list_names(void) {
  static const char IMPORT[] = "(import (sample))";
  scheme_gc *gc = scheme_gc_new();
  scheme_value ports[3] = {scheme_false(), scheme_false(), scheme_false()};
  SCHEME_GC_PROTECT_ARRAY(gc, ports);
  scheme_vm *vm = NULL;
  scheme__modules *modules = NULL;
  char *message = NULL;
  scheme_value result;
  if (scheme_open_input_utf8(gc, (const uint8_t *)IMPORT, sizeof(IMPORT) - 1,
                             &ports[0]) != SCHEME_OK ||
      scheme_open_output_string(gc, &ports[1]) != SCHEME_OK ||
      scheme_vm_new(gc, ports[0], ports[1], ports[1], &vm) != SCHEME_OK ||
      (modules = scheme__modules_new(vm)) == NULL ||
      scheme__modules_add(modules, scheme_module_entry(), &message) !=
          SCHEME_OK ||
      scheme_read(gc, ports[0], NULL, &ports[2], NULL) != SCHEME_OK ||
      scheme_vm_eval(vm, ports[2], NULL, &result, NULL) != SCHEME_OK)
    abort();
  const idmap *cells = scheme__environment_of(scheme_vm_environment(vm))->cells;
  size_t index = 0;
  uintptr_t symbol, cell;
  while (idmap_next(cells, &index, &symbol, &cell)) {
    if (!scheme_is_procedure(scheme__cell_of(cell)->value))
      continue;
    size_t len;
    const uint8_t *name = scheme_symbol_name_utf8(symbol, &len);
    char **more = realloc(names, (name_count + 1) * sizeof(*names));
    char *copy = malloc(len + 1);
    if (more == NULL || copy == NULL)
      abort();
    names = more;
    memcpy(copy, name, len);
    copy[len] = '\0';
    names[name_count++] = copy;
  }
  qsort(names, name_count, sizeof(*names), compare_names);
  /* The modules and the machine release their roots first. */
  scheme__modules_free(modules);
  scheme_vm_free(vm);
  SCHEME_GC_UNPROTECT(gc, ports);
  scheme_gc_free(gc);
}

int LLVMFuzzerInitialize(int *argc, char ***argv) {
  (void)argc;
  (void)argv;
  list_names();
  return 0;
}

/* Takes the bytes of the input one at a time, zeros once they run out. */
typedef struct {
  const uint8_t *data;
  size_t size;
  size_t at;
} input;

static unsigned next(input *in) {
  return in->at < in->size ? in->data[in->at++] : 0;
}

/* Counts the output of an evaluation against its limit. */
typedef struct {
  size_t written;
} sink;

static bool count_output(void *data, scheme_stream stream, const char *text,
                         size_t len) {
  (void)stream;
  (void)text;
  sink *out = data;
  out->written += len;
  if (out->written > OUTPUT_LIMIT) {
    fprintf(stderr, "%zu bytes written beyond the limit\n", out->written);
    abort();
  }
  return true;
}

static bool show;

/* Evaluates text, checks how it ended and tells whether no limit did. */
static bool evaluate(scheme_instance *instance, sink *out, const char *text) {
  out->written = 0;
  char *result;
  scheme_result r = scheme_instance_eval(instance, text, strlen(text), &result);
  if (show)
    fprintf(stderr, "%s\n  => %d: %s\n", text, (int)r,
            result != NULL ? result : "(no text)");
  /* No capability, time limit or interrupt lets anything else end it. */
  bool possible = r == SCHEME_RESULT_OK || r == SCHEME_RESULT_ERROR ||
                  r == SCHEME_RESULT_OUT_OF_MEMORY ||
                  r == SCHEME_RESULT_STEP_LIMIT ||
                  r == SCHEME_RESULT_OUTPUT_LIMIT;
  if (result == NULL || !possible ||
      (r == SCHEME_RESULT_OUT_OF_MEMORY &&
       strcmp(result, "out of memory") != 0) ||
      (r == SCHEME_RESULT_OUTPUT_LIMIT &&
       strcmp(result, "output limit reached") != 0)) {
    fprintf(stderr, "%s\n  ended by %d: %s\n", text, (int)r,
            result != NULL ? result : "(no text)");
    abort();
  }
  free(result);
  return r == SCHEME_RESULT_OK || r == SCHEME_RESULT_ERROR;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
  show = getenv("SCHEME_FUZZ_SHOW") != NULL;
  input in = {data, size, 0};
  unsigned flags = next(&in);
  sink out = {0};
  scheme_config config = {0};
  config.memory_limit = MEMORY + flags % MEMORY_STEPS * MEMORY_STEP;
  config.stack_limit = flags / MEMORY_STEPS % 2 == 0 ? 0 : 1 << 12;
  config.step_limit = STEPS;
  config.output_limit = OUTPUT_LIMIT;
  config.number_bits = 4096;
  config.hash_key[0] = 1;
  config.hash_key[1] = 2;
  config.write = count_output;
  config.data = &out;

  /* Each call keeps what it returns in a slot, which later calls may pass. */
  static char calls[MAX_CALLS][MAX_TEXT];
  size_t count = 0;
  while (count < MAX_CALLS && in.at < in.size) {
    /* Apart, as the order of operands is unspecified. */
    unsigned which = next(&in) << 8;
    which |= next(&in);
    unsigned argc = next(&in) % (MAX_ARGS + 1);
    char *text = calls[count];
    int n = snprintf(text, MAX_TEXT, "(keep! %u (lambda () (%s",
                     next(&in) % SLOTS, names[which % name_count]);
    for (unsigned k = 0; k < argc; k++) {
      unsigned pick = next(&in) % (POOL_SIZE + SLOTS);
      if (pick < POOL_SIZE)
        n += snprintf(text + n, MAX_TEXT - (size_t)n, " %s", POOL[pick]);
      else
        n += snprintf(text + n, MAX_TEXT - (size_t)n, " (vector-ref r %u)",
                      pick - POOL_SIZE);
    }
    snprintf(text + n, MAX_TEXT - (size_t)n, ")))");
    count++;
  }

  scheme_instance *instance = scheme_instance_new(&config);
  if (instance == NULL)
    return 0;
  if (scheme_instance_add_module(instance, scheme_module_entry(), NULL) !=
      SCHEME_RESULT_OK) {
    scheme_instance_free(instance);
    return 0;
  }
  bool clean = evaluate(instance, &out, SETUP);
  size_t held = SIZE_MAX;
  for (int round = 0; round < ROUNDS; round++) {
    for (size_t k = 0; k < count; k++)
      clean = evaluate(instance, &out, calls[k]) && clean;
    /* Whatever happened, the instance goes on. */
    char *result;
    scheme_result r =
        scheme_instance_eval(instance, "(car (list 3))", 14, &result);
    if (r != SCHEME_RESULT_OUT_OF_MEMORY &&
        (r != SCHEME_RESULT_OK || result == NULL || strcmp(result, "3\n"))) {
      fprintf(stderr, "after the calls: %d: %s\n", (int)r,
              result != NULL ? result : "(no text)");
      abort();
    }
    free(result);
    /* Without what the calls kept, nothing stays behind. */
    clean = evaluate(instance, &out, SETUP) && clean;
    size_t now = scheme_instance_memory(instance);
    if (show)
      fprintf(stderr, "round %d: %zu bytes, %zu before\n", round, now, held);
    /* Running into a limit at another place may leave more grown. */
    if (clean && round >= WARMUP && now > held) {
      fprintf(stderr, "round %d: %zu bytes held, %zu before\n", round, now,
              held);
      abort();
    }
    held = now;
  }
  scheme_instance_free(instance);
  return 0;
}
