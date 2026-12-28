/*
 * Runs operations that the input picks on a hash table of the module of
 * SRFI 125, of a kind the input picks, and on an association list as
 * reference, which must agree after each operation and at the end. Keys
 * come from a pool of values that tend to collide, with fresh pairs and
 * vectors for eq? and eqv?, and garbage made between operations has the
 * collector move them. Set SCHEME_FUZZ_SHOW to print how the run ended.
 */
#include "hash-tables.h"
#include "scheme.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { STEPS = 5000000, MEMORY = 64 << 20 };

static const char SETUP[] =
    "(import (scheme base) (scheme char) (srfi 125) (srfi 128))"
    "(define (keys-for kind)"
    "  (case kind"
    "    ((3 4) (vector \"\" \"a\" \"A\" \"b\" \"ab\" \"AB\" \"\\x3bb;\""
    "                   \"\\x39b;\" (make-string 40 #\\x) (string #\\a)))"
    "    (else (vector 0 1 -1 (expt 2 70) (- (expt 2 70)) 1.5 0.0 -0.0 3/4"
    "                  \"a\" (string #\\a) 'x 'y #\\a #\\A (list 1) (list 1)"
    "                  (vector 2) (vector 2) '() #t #f (list \"a\" 'x)"
    "                  (make-vector 3 'q) (cons 1 2) 1.0 (expt 2 61)))))"
    "(define (equivalence kind)"
    "  (vector-ref (vector eq? eqv? equal? string=? string-ci=? equal?)"
    "              kind))"
    "(define (new-table kind)"
    "  (if (= kind 5)"
    "      (make-hash-table (make-default-comparator))"
    "      (make-hash-table (equivalence kind))))"
    "(define (find same? key alist)"
    "  (cond ((null? alist) #f)"
    "        ((same? (caar alist) key) (car alist))"
    "        (else (find same? key (cdr alist)))))"
    "(define (remove same? key alist)"
    "  (cond ((null? alist) '())"
    "        ((same? (caar alist) key) (cdr alist))"
    "        (else (cons (car alist) (remove same? key (cdr alist))))))"
    "(define (garbage n)"
    "  (let loop ((k 0) (l '()))"
    "    (if (< k n) (loop (+ k 1) (cons (make-vector 4 k) l)) (length l))))"
    "(define (agree what a b)"
    "  (unless (equal? a b) (error \"differ:\" what a b)))"
    "(define (same-contents t model same?)"
    "  (agree 'size (hash-table-size t) (length model))"
    "  (for-each (lambda (p) (agree 'value (hash-table-ref t (car p)"
    "                                                 (lambda () 'missing))"
    "                               (cdr p)))"
    "            model)"
    "  (hash-table-for-each"
    "    (lambda (k v) (agree 'entry v (cdr (or (find same? k model)"
    "                                           (cons k 'absent)))))"
    "    t))";

static const char SETUP_RUN[] =
    "(define (run text)"
    "  (let* ((kind (if (> (string-length text) 0)"
    "                   (modulo (char->integer (string-ref text 0)) 6) 0))"
    "         (keys (keys-for kind))"
    "         (same? (equivalence kind))"
    "         (t (new-table kind)))"
    "    (let loop ((i 1) (model '()) (copy #f) (copy-model '()))"
    "      (if (>= (+ i 1) (string-length text))"
    "          (begin (same-contents t model same?)"
    "                 (when copy (same-contents copy copy-model same?)))"
    "          (let* ((op (modulo (char->integer (string-ref text i)) 11))"
    "                 (key (vector-ref keys"
    "                                  (modulo (char->integer"
    "                                           (string-ref text (+ i 1)))"
    "                                          (vector-length keys))))"
    "                 (old (find same? key model)))"
    "            (case op"
    "              ((0 1 2) (hash-table-set! t key i)"
    "               (loop (+ i 2) (cons (cons key i) (remove same? key model))"
    "                     copy copy-model))"
    "              ((3) (agree 'delete (hash-table-delete! t key)"
    "                          (if old 1 0))"
    "               (loop (+ i 2) (remove same? key model) copy copy-model))"
    "              ((4) (agree 'ref (hash-table-ref/default t key 'none)"
    "                          (if old (cdr old) 'none))"
    "               (loop (+ i 2) model copy copy-model))"
    "              ((5) (agree 'intern (hash-table-intern! t key (lambda () i))"
    "                          (if old (cdr old) i))"
    "               (loop (+ i 2) (if old model (cons (cons key i) model))"
    "                     copy copy-model))"
    "              ((6) (hash-table-update!/default t key (lambda (v) (+ v 1))"
    "                                               0)"
    "               (let ((v (+ (if old (cdr old) 0) 1)))"
    "                 (loop (+ i 2) (cons (cons key v)"
    "                                     (remove same? key model))"
    "                       copy copy-model)))"
    "              ((7) (if (null? model)"
    "                       (loop (+ i 2) model copy copy-model)"
    "                       (call-with-values (lambda () (hash-table-pop! t))"
    "                         (lambda (k v)"
    "                           (agree 'pop v (cdr (or (find same? k model)"
    "                                                  (cons k 'absent))))"
    "                           (loop (+ i 2) (remove same? k model) copy"
    "                                 copy-model)))))"
    "              ((8) (garbage (* 50 (+ 1 (char->integer"
    "                                         (string-ref text (+ i 1))))))"
    "               (loop (+ i 2) model copy copy-model))"
    "              ((9) (agree 'contains (hash-table-contains? t key)"
    "                          (if old #t #f))"
    "               (loop (+ i 2) model copy copy-model))"
    "              (else (loop (+ i 2) model (hash-table-copy t #t)"
    "                          model)))))))"
    "  #t)";

static const char RUN[] = "(run (input))";

static const char *text;
static size_t text_len;

static bool input(scheme_call *call, void *data) {
  (void)data;
  return scheme_call_return_string(call, text, text_len);
}

static void fail(const char *what, scheme_result r, const char *out) {
  fprintf(stderr, "%s: ended by %d: %s\n", what, (int)r,
          out != NULL ? out : "(no text)");
  abort();
}

static scheme_instance *make_instance(void) {
  scheme_config config = {.memory_limit = MEMORY, .step_limit = STEPS};
  scheme_instance *instance = scheme_instance_new(&config);
  char *out;
  if (instance == NULL)
    fail("new instance", SCHEME_RESULT_OUT_OF_MEMORY, NULL);
  scheme_result r =
      scheme_instance_add_module(instance, scheme_hash_tables(), &out);
  if (r != SCHEME_RESULT_OK)
    fail("adding the module", r, out);
  if (!scheme_instance_define(instance, "input", 0, 0, input, NULL))
    fail("defining input", SCHEME_RESULT_OUT_OF_MEMORY, NULL);
  r = scheme_instance_eval(instance, SETUP, sizeof(SETUP) - 1, &out);
  if (r != SCHEME_RESULT_OK)
    fail("setup", r, out);
  free(out);
  r = scheme_instance_eval(instance, SETUP_RUN, sizeof(SETUP_RUN) - 1, &out);
  if (r != SCHEME_RESULT_OK)
    fail("setup", r, out);
  free(out);
  return instance;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
  static scheme_instance *instance;
  if (instance == NULL)
    instance = make_instance();
  /* Each byte a character, as UTF-8. */
  char *utf8 = malloc(size * 2 + 1);
  if (utf8 == NULL)
    return 0;
  size_t n = 0;
  for (size_t k = 0; k < size; k++) {
    if (data[k] < 0x80) {
      utf8[n++] = (char)data[k];
    } else {
      utf8[n++] = (char)(0xc0 | data[k] >> 6);
      utf8[n++] = (char)(0x80 | (data[k] & 0x3f));
    }
  }
  text = utf8;
  text_len = n;
  char *out;
  scheme_result r = scheme_instance_eval(instance, RUN, sizeof(RUN) - 1, &out);
  if (getenv("SCHEME_FUZZ_SHOW") != NULL)
    fprintf(stderr, "-> %d: %s\n", (int)r, out != NULL ? out : "(no text)");
  if (out == NULL || (r != SCHEME_RESULT_OK && r != SCHEME_RESULT_STEP_LIMIT &&
                      r != SCHEME_RESULT_OUT_OF_MEMORY))
    fail("run", r, out);
  free(out);
  free(utf8);
  return 0;
}
