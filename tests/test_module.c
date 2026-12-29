#include "check.h"
#include "module.h"
#include "port.h"
#include "reader.h"
#include "scheme.h"
#include "str.h"

#include <stdlib.h>

const scheme_module *scheme_module_entry(void);
extern long sample_finalized;

/* Evaluates text and checks the result and the text that comes back. */
#define CHECK_EVAL(instance, program, result, expected)                        \
  do {                                                                         \
    char *check_text_;                                                         \
    CHECK_EQ_INT(scheme_instance_eval((instance), (program), strlen(program),  \
                                      &check_text_),                           \
                 (result));                                                    \
    CHECK(check_text_ != NULL);                                                \
    if (check_text_ != NULL)                                                   \
      CHECK_EQ_BYTES(check_text_, strlen(check_text_), (expected));            \
    free(check_text_);                                                         \
  } while (0)

/* Like CHECK_EVAL, but only for the text to contain expected. */
#define CHECK_EVAL_HAS(instance, program, result, expected)                    \
  do {                                                                         \
    char *check_text_;                                                         \
    CHECK_EQ_INT(scheme_instance_eval((instance), (program), strlen(program),  \
                                      &check_text_),                           \
                 (result));                                                    \
    CHECK(check_text_ != NULL && strstr(check_text_, (expected)) != NULL);     \
    if (check_text_ != NULL && strstr(check_text_, (expected)) == NULL)        \
      fprintf(stderr, "  got: %s\n", check_text_);                             \
    free(check_text_);                                                         \
  } while (0)

/* Adds a module and checks how that ended and the text that tells why. */
static void check_add(scheme_instance *instance, const scheme_module *module,
                      scheme_result expected, const char *text) {
  char *why;
  scheme_result r = scheme_instance_add_module(instance, module, &why);
  CHECK_EQ_INT(r, expected);
  if (text == NULL) {
    CHECK(why == NULL);
  } else {
    CHECK(why != NULL && strstr(why, text) != NULL);
    if (why != NULL && strstr(why, text) == NULL)
      fprintf(stderr, "  got: %s\n", why);
  }
  free(why);
}

static scheme_instance *with_sample(const scheme_config *config) {
  scheme_instance *instance = scheme_instance_new(config);
  CHECK(instance != NULL);
  check_add(instance, scheme_module_entry(), SCHEME_RESULT_OK, NULL);
  CHECK_EVAL(instance, "(import (sample))", SCHEME_RESULT_OK, "");
  return instance;
}

static void test_values(void) {
  scheme_instance *a = with_sample(NULL);
  CHECK_EVAL(a, "(add 2 40)", SCHEME_RESULT_OK, "42\n");
  CHECK_EVAL(a, "(twice 21)", SCHEME_RESULT_OK, "42\n");
  CHECK_EVAL_HAS(a, "(add 1 'x)", SCHEME_RESULT_ERROR,
                 "add: wrong type of argument x");
  CHECK_EVAL_HAS(a, "(add 1)", SCHEME_RESULT_ERROR,
                 "add: expected 2 arguments, got 1");
  CHECK_EVAL_HAS(a, "(add 4611686018427387903 4611686018427387903)",
                 SCHEME_RESULT_OK, "9223372036854775806");
  CHECK_EVAL_HAS(a, "(add 9223372036854775807 1)", SCHEME_RESULT_ERROR,
                 "add: too large");
  CHECK_EVAL(a, "(reverse-string \"a\\x3bb;b\")", SCHEME_RESULT_OK,
             "\"b\xce\xbb"
             "a\"\n");
  CHECK_EVAL(a, "(reverse-string \"\")", SCHEME_RESULT_OK, "\"\"\n");
  CHECK_EVAL(a, "(call-with-values (lambda () (two-values 1 'b)) list)",
             SCHEME_RESULT_OK, "(1 b)\n");
  CHECK_EVAL(a, "(parse \"1e3\")", SCHEME_RESULT_OK, "1000.0\n");
  CHECK_EVAL(a, "(parse \"#xff\")", SCHEME_RESULT_OK, "255\n");
  CHECK_EVAL(a, "(parse \"abc\")", SCHEME_RESULT_OK, "#f\n");
  CHECK_EVAL(a, "(number-text 255 16)", SCHEME_RESULT_OK, "\"ff\"\n");
  CHECK_EVAL(a, "(number-text (expt 10 30) 10)", SCHEME_RESULT_OK,
             "\"1000000000000000000000000000000\"\n");
  CHECK_EVAL(a, "(number-text 1.5 10)", SCHEME_RESULT_OK, "\"1.5\"\n");
  CHECK_EVAL_HAS(a, "(number-text 1.5 16)", SCHEME_RESULT_ERROR,
                 "number_text: no such radix for the number");
  CHECK_EVAL(a, "(byte-sum #u8(1 2 255))", SCHEME_RESULT_OK, "258\n");
  CHECK_EVAL(a, "(sample-equal? (list 1 \"a\" #(2)) (list 1 \"a\" #(2)))",
             SCHEME_RESULT_OK, "#t\n");
  CHECK_EVAL(a, "(sample-equal? (list 1) (list 2))", SCHEME_RESULT_OK, "#f\n");
  CHECK_EVAL(a, "(vector-length (vector-fill 1000))", SCHEME_RESULT_OK,
             "1000\n");
  CHECK_EVAL(a, "(allowed?)", SCHEME_RESULT_OK, "#f\n");
  scheme_instance_free(a);
}

static void test_procedures(void) {
  scheme_instance *a = with_sample(NULL);
  CHECK_EVAL(a, "(define c (make-counter)) (c) (c) (c)", SCHEME_RESULT_OK,
             "3\n");
  CHECK_EVAL(a, "(define d (make-counter)) (d)", SCHEME_RESULT_OK, "1\n");
  CHECK_EVAL(a, "(c)", SCHEME_RESULT_OK, "4\n");
  CHECK_EVAL(a, "c", SCHEME_RESULT_OK, "#<procedure counter>\n");
  CHECK_EVAL(a, "(sample-map (lambda (x) (* x x)) '(1 2 3))", SCHEME_RESULT_OK,
             "(1 4 9)\n");
  CHECK_EVAL(a, "(sample-map car '())", SCHEME_RESULT_OK, "()\n");
  CHECK_EVAL(a, "(sample-map (lambda (x) (sample-map - x)) '((1 2) (3)))",
             SCHEME_RESULT_OK, "((-1 -2) (-3))\n");
  CHECK_EVAL_HAS(a, "(sample-map 5 '(1))", SCHEME_RESULT_ERROR,
                 "sample-map: wrong type of argument 5");
  CHECK_EVAL_HAS(a, "(sample-map values '(1))", SCHEME_RESULT_OK, "(1)");
  CHECK_EVAL_HAS(a, "(sample-map (lambda (x) (values)) '(1))",
                 SCHEME_RESULT_ERROR, "sample-map: expected one value");
  /* Errors and escapes through the procedure called. */
  CHECK_EVAL(a,
             "(guard (e (#t (error-object-message e)))"
             "  (sample-map (lambda (x) (error \"inside\" x)) '(1)))",
             SCHEME_RESULT_OK, "\"inside\"\n");
  CHECK_EVAL(a,
             "(call/cc (lambda (k) (sample-map (lambda (x) (k 'out)) '(1))))",
             SCHEME_RESULT_OK, "out\n");
  /*
   * Reentering a continuation captured in the middle of a mapping resumes
   * with the state as the mapping left it.
   */
  CHECK_EVAL(a,
             "(let ((k #f) (n 0))"
             "  (let ((r (sample-map (lambda (x) (call/cc (lambda (c)"
             "             (if (= x 2) (set! k c)) x))) '(1 2 3))))"
             "    (set! n (+ n 1))"
             "    (if (< n 3) (k 20) (list n r))))",
             SCHEME_RESULT_OK, "(3 (1 2 3 20 20))\n");
  /* Deep in Scheme while the C stack stays flat. */
  CHECK_EVAL(a,
             "(define (deep n) (if (= n 0) 0"
             "  (+ 1 (car (sample-map deep (list (- n 1)))))))"
             "(deep 10000)",
             SCHEME_RESULT_OK, "10000\n");
  CHECK_EVAL(a, "(sample-apply + 1 2 3)", SCHEME_RESULT_OK, "6\n");
  CHECK_EVAL(a, "(sample-apply list)", SCHEME_RESULT_OK, "()\n");
  CHECK_EVAL_HAS(a, "(sample-apply 5 1)", SCHEME_RESULT_ERROR,
                 "not a procedure");
  CHECK_EVAL(a, "(spin 100000)", SCHEME_RESULT_OK, "100000\n");
  scheme_instance_free(a);
}

static void test_objects_and_errors(void) {
  scheme_instance *a = with_sample(NULL);
  CHECK_EVAL(a, "(box 1)", SCHEME_RESULT_OK, "#<box>\n");
  CHECK_EVAL(a, "(unbox (box '(a b)))", SCHEME_RESULT_OK, "(a b)\n");
  CHECK_EVAL(a, "(list (box? (box 1)) (box? 1) (box? (make-counter)))",
             SCHEME_RESULT_OK, "(#t #f #f)\n");
  CHECK_EVAL(a, "(equal? (box 1) (box 1))", SCHEME_RESULT_OK, "#f\n");
  CHECK_EVAL_HAS(a, "(unbox 1)", SCHEME_RESULT_ERROR,
                 "unbox: wrong type of argument 1");
  /* Boxes go with the collections, and their finalizer runs. */
  long before = sample_finalized;
  CHECK_EVAL(a,
             "(let loop ((k 0)) (if (< k 1000) (begin (box k) (loop (+ k "
             "1)))))",
             SCHEME_RESULT_OK, "");
  scheme_instance_memory(a);
  CHECK(sample_finalized - before >= 1000);

  CHECK_EVAL(a,
             "(guard (e ((sample-error? e) (list (error-object-message e)"
             "  (error-object-irritants e) (error-object? e))))"
             "  (sample-fail \"bad\" 1 'two))",
             SCHEME_RESULT_OK, "(\"bad\" (1 two) #t)\n");
  CHECK_EVAL(a,
             "(list (sample-error? (guard (e (#t e)) (error \"x\")))"
             "  (sample-error? 5))",
             SCHEME_RESULT_OK, "(#f #f)\n");
  CHECK_EVAL_HAS(a, "(sample-fail \"plain message\" 3)", SCHEME_RESULT_ERROR,
                 "plain message 3");
  CHECK_EVAL_HAS(a, "(mistake)", SCHEME_RESULT_ERROR,
                 "mistake: car: not a valid handle");
  CHECK_EVAL_HAS(a, "(late-fail 7)", SCHEME_RESULT_ERROR,
                 "late-fail: wrong type of argument 7");
  CHECK_EVAL_HAS(a, "(stop)", SCHEME_RESULT_ERROR,
                 "stop: stopped without a failure");
  /* The instance goes on after mistakes. */
  CHECK_EVAL(a, "(add 1 2)", SCHEME_RESULT_OK, "3\n");
  scheme_instance_free(a);
}

static void test_hashes(void) {
  scheme_instance *a = with_sample(NULL);
  CHECK_EVAL(a,
             "(define (h x how) (call-with-values (lambda () (hash x how))"
             "  (lambda (n stable) n)))"
             "(define (stable? x how) (call-with-values (lambda () (hash x "
             "how)) (lambda (n s) s)))"
             "(list (= (h \"abc\" 'equal) (h (string #\\a #\\b #\\c) 'equal))"
             "  (= (h '(1 (2 #(3))) 'equal) (h (list 1 (list 2 (vector 3)))"
             "     'equal))"
             "  (= (h \"abc\" 'string) (h (string-copy \"abc\") 'string))"
             "  (= (h \"Hello \\x3bb;\" 'string-ci) (h \"hELLO \\x39b;\""
             "     'string-ci))"
             "  (= (h (expt 2 100) 'eqv) (h (expt 2 100) 'eqv))"
             "  (= (h 1/3 'eqv) (h (/ 2 6) 'eqv))"
             "  (= (h 1.5 'eqv) (h (/ 3. 2) 'eqv))"
             "  (= (h 'sym 'eq) (h 'sym 'eq))"
             "  (stable? 'sym 'eq) (stable? 5 'eq) (stable? (list 1) 'eq)"
             "  (stable? (expt 2 100) 'eqv))",
             SCHEME_RESULT_OK, "(#t #t #t #t #t #t #t #t #t #t #f #t)\n");
  CHECK_EVAL(a,
             "(define l (let ((l (list 1 2))) (set-cdr! (cdr l) l) l))"
             "(= (h l 'equal) (h l 'equal))",
             SCHEME_RESULT_OK, "#t\n");
  CHECK_EVAL(a, "(not (= (h \"abc\" 'equal) (h \"abd\" 'equal)))",
             SCHEME_RESULT_OK, "#t\n");
  CHECK_EVAL(a,
             "(let ((m (moves)))"
             "  (let loop ((k 0)) (if (< k 100000) (begin (cons k k)"
             "    (loop (+ k 1)))))"
             "  (> (moves) m))",
             SCHEME_RESULT_OK, "#t\n");
  /* Young objects may move at any collection, old ones at major ones. */
  CHECK_EVAL(a,
             "(define young (list 1))"
             "(define before (life young))"
             "(define (churn n) (let loop ((k 0)) (if (< k n) (begin"
             "  (make-vector 10 k) (loop (+ k 1))))))"
             "(churn 300000)"
             "(define m (major-moves))"
             "(define keep '())"
             "(let loop ((k 0)) (when (and (= m (major-moves)) (< k 4000))"
             "  (set! keep (cons (make-vector 1000 k) keep)) (loop (+ k 1))))"
             "(set! keep '())"
             "(list (life 'sym) (life 5) (life (expt 2 100)) before"
             "      (life young) (> (major-moves) m))",
             SCHEME_RESULT_OK, "(stable stable any any major #t)\n");
  scheme_instance_free(a);
}

static void test_ports(void) {
  scheme_instance *a = with_sample(NULL);
  CHECK_EVAL(a,
             "(define p (open-input-string \"  hello world\"))"
             "(list (read-word p) (read-word p) (read-word p))",
             SCHEME_RESULT_OK, "(\"hello\" \"world\" #<eof>)\n");
  CHECK_EVAL(a,
             "(let ((p (open-output-string))) (write-text p \"h\\x3bb;\")"
             "  (get-output-string p))",
             SCHEME_RESULT_OK, "\"h\xce\xbb\"\n");
  CHECK_EVAL_HAS(a, "(read-word (open-output-string))", SCHEME_RESULT_ERROR,
                 "read-word: wrong type of argument");
  CHECK_EVAL_HAS(a, "(write-text (open-input-string \"\") \"x\")",
                 SCHEME_RESULT_ERROR, "write-text: wrong type of argument");
  scheme_instance_free(a);
}

static void test_limits(void) {
  scheme_config config = {0};
  config.memory_limit = 4 << 20;
  config.step_limit = 200000;
  config.number_bits = 4096;
  scheme_instance *a = with_sample(&config);
  CHECK_EVAL(a, "(spin 1000000)", SCHEME_RESULT_STEP_LIMIT,
             "step limit reached");
  CHECK_EVAL_HAS(a, "(sample-map (lambda (x) (let loop () (loop))) '(1))",
                 SCHEME_RESULT_STEP_LIMIT, "step limit reached");
  CHECK_EVAL_HAS(a,
                 "(sample-map (lambda (x) (make-vector 100000 x))"
                 "  (vector->list (make-vector 100)))",
                 SCHEME_RESULT_OUT_OF_MEMORY, "out of memory");
  CHECK_EVAL_HAS(a, "(vector-fill 1000000)", SCHEME_RESULT_OUT_OF_MEMORY,
                 "out of memory");
  CHECK_EVAL_HAS(a, "(parse (make-string 2000 #\\9))", SCHEME_RESULT_ERROR,
                 "implementation restriction");
  CHECK_EVAL(a, "(add 1 2)", SCHEME_RESULT_OK, "3\n");
  scheme_instance_free(a);
}

static scheme_native_result init_failing(scheme_context *cx,
                                         const scheme_module_api *api) {
  return api->fail(cx, "cannot start", 0, NULL);
}

static scheme_native_result init_bad_source(scheme_context *cx,
                                            const scheme_module_api *api) {
  static const char SOURCE[] = "(define-library (bad) (import (nowhere)))";
  if (!api->evaluate(cx, SOURCE, sizeof(SOURCE) - 1))
    return SCHEME_NATIVE_STOP;
  return SCHEME_NATIVE_RETURN;
}

static scheme_native_result init_misuse(scheme_context *cx,
                                        const scheme_module_api *api) {
  return api->give(cx, 1);
}

static scheme_native_result init_raising(scheme_context *cx,
                                         const scheme_module_api *api) {
  static const char SOURCE[] = "(car '())";
  return api->evaluate(cx, SOURCE, sizeof(SOURCE) - 1) ? SCHEME_NATIVE_RETURN
                                                       : SCHEME_NATIVE_STOP;
}

static void test_adding(void) {
  scheme_instance *a = scheme_instance_new(NULL);
  const scheme_module newer = {SCHEME_MODULE_MAJOR, SCHEME_MODULE_MINOR + 1,
                               "newer", init_failing};
  const scheme_module other = {SCHEME_MODULE_MAJOR + 1, 0, "other",
                               init_failing};
  const scheme_module failing = {SCHEME_MODULE_MAJOR, 0, "failing",
                                 init_failing};
  const scheme_module bad_source = {SCHEME_MODULE_MAJOR, 0, "bad-source",
                                    init_bad_source};
  const scheme_module misuse = {SCHEME_MODULE_MAJOR, 0, "misuse", init_misuse};
  const scheme_module raising = {SCHEME_MODULE_MAJOR, 0, "raising",
                                 init_raising};
  const scheme_module nameless = {SCHEME_MODULE_MAJOR, 0, NULL, init_failing};
  check_add(a, &newer, SCHEME_RESULT_ERROR,
            "module newer: built for version 1.2 of the interface, not 1.1");
  check_add(a, &other, SCHEME_RESULT_ERROR, "built for version 2.0");
  check_add(a, &nameless, SCHEME_RESULT_ERROR, "not a module");
  check_add(a, NULL, SCHEME_RESULT_ERROR, "not a module");
  check_add(a, &failing, SCHEME_RESULT_ERROR, "module failing: cannot start");
  check_add(a, &bad_source, SCHEME_RESULT_ERROR,
            "module bad-source: bad-source:1:31: syntax error: library not "
            "found: (nowhere)");
  check_add(a, &misuse, SCHEME_RESULT_ERROR,
            "module misuse: give: only for native procedures");
  check_add(a, &raising, SCHEME_RESULT_ERROR, "module raising:");
  check_add(a, scheme_module_entry(), SCHEME_RESULT_OK, NULL);
  check_add(a, scheme_module_entry(), SCHEME_RESULT_ERROR,
            "module sample: added already");
  /* What init saw stays hidden from programs. */
  CHECK_EVAL_HAS(a, "(import (native))", SCHEME_RESULT_ERROR,
                 "library not found");
  CHECK_EVAL_HAS(a, "add", SCHEME_RESULT_ERROR, "unbound variable");
  CHECK_EVAL(a, "(import (only (sample) twice)) (twice 2)", SCHEME_RESULT_OK,
             "4\n");
  scheme_instance_free(a);
}

/*
 * Runs a program with a collection at every allocation, which moves every
 * object that handles hold, and checks what it printed.
 */
static void check_stressed(const char *program, const char *expected) {
  scheme_gc *gc = scheme_gc_new();
  scheme_value ports[3] = {scheme_false(), scheme_false(), scheme_false()};
  SCHEME_GC_PROTECT_ARRAY(gc, ports);
  scheme_vm *vm = NULL;
  CHECK(scheme_open_input_utf8(gc, (const uint8_t *)program, strlen(program),
                               &ports[0]) == SCHEME_OK);
  CHECK(scheme_open_output_string(gc, &ports[1]) == SCHEME_OK);
  CHECK(scheme_vm_new(gc, ports[0], ports[1], ports[1], &vm) == SCHEME_OK);
  scheme__modules *m = scheme__modules_new(vm);
  CHECK(m != NULL);
  char *message;
  CHECK(scheme__modules_add(m, scheme_module_entry(), &message) == SCHEME_OK);
  free(message);
  scheme__gc_set_stress(gc, 1);
  scheme_status s = SCHEME_OK;
  for (;;) {
    scheme_value form, result;
    s = scheme_read(gc, ports[0], NULL, &form, NULL);
    if (s != SCHEME_OK || scheme_is_eof(form))
      break;
    s = scheme_vm_eval(vm, form, NULL, &result, NULL);
    if (s != SCHEME_OK)
      break;
  }
  scheme__gc_set_stress(gc, 0);
  CHECK_EQ_INT(s, SCHEME_OK);
  scheme_value text;
  CHECK(scheme_get_output_string(gc, ports[1], &text) == SCHEME_OK);
  size_t len = scheme_string_utf8_length(text);
  char *out = malloc(len + 1);
  scheme_string_to_utf8(text, (uint8_t *)out);
  CHECK_EQ_BYTES(out, len, expected);
  free(out);
  scheme__modules_free(m);
  scheme_vm_free(vm);
  SCHEME_GC_UNPROTECT(gc, ports);
  scheme_gc_free(gc);
}

static void test_stress(void) {
  check_stressed("(import (scheme base) (scheme write) (sample))"
                 "(write (sample-map (lambda (x) (reverse-string x))"
                 "  '(\"ab\" \"cd\" \"ef\")))"
                 "(define c (make-counter)) (c) (write (c))"
                 "(write (unbox (box (list 1 2))))"
                 "(write (call-with-values (lambda () (two-values 'a 'b)) "
                 "list))"
                 "(write (guard (e ((sample-error? e) (error-object-irritants "
                 "e))) (sample-fail \"x\" (list 1) \"y\")))"
                 "(write (vector-ref (vector-fill 50) 49))"
                 "(write (sample-apply list 1 2))"
                 "(write (parse \"12345678901234567890123\"))",
                 "(\"ba\" \"dc\" \"fe\")2(1 2)(a b)((1) \"y\")\"x\"(1 2)"
                 "12345678901234567890123");
}

int main(void) {
  test_values();
  test_procedures();
  test_objects_and_errors();
  test_hashes();
  test_ports();
  test_limits();
  test_adding();
  test_stress();
  return CHECK_DONE();
}
