#include "check.h"
#include "hash-tables.h"
#include "module.h"
#include "port.h"
#include "reader.h"
#include "scheme.h"
#include "str.h"

#include <stdlib.h>
#include <string.h>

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

static scheme_instance *with_tables(const scheme_config *config,
                                    const char *imports) {
  scheme_instance *instance = scheme_instance_new(config);
  CHECK(instance != NULL);
  char *why;
  CHECK_EQ_INT(scheme_instance_add_module(instance, scheme_hash_tables(), &why),
               SCHEME_RESULT_OK);
  if (why != NULL)
    fprintf(stderr, "  got: %s\n", why);
  free(why);
  CHECK_EVAL(instance, imports, SCHEME_RESULT_OK, "");
  return instance;
}

/* Procedures that the checks of SRFI 125 share. */
static const char HELPERS[] =
    "(import (scheme base) (scheme write) (scheme char) (srfi 128)"
    "        (srfi 125))"
    "(define (sorted-keys t) (list-sort (hash-table-keys t)))"
    "(define (list-sort l)"
    "  (let loop ((l l) (out '()))"
    "    (if (null? l) out"
    "        (loop (cdr l)"
    "              (let insert ((out out))"
    "                (cond ((null? out) (list (car l)))"
    "                      ((<? (make-default-comparator) (car l) (car out))"
    "                       (cons (car l) out))"
    "                      (else (cons (car out) (insert (cdr out))))))))))"
    "(define (garbage n)"
    "  (let loop ((k 0) (l '()))"
    "    (if (< k n) (loop (+ k 1) (cons (make-vector 8 k) l)) (length l))))";

static void test_comparators(void) {
  scheme_instance *a =
      with_tables(NULL, "(import (scheme base) (scheme char) (srfi 128))"
                        "(define d (make-default-comparator))");
  CHECK_EVAL(a, "(list (comparator? d) (comparator? car))", SCHEME_RESULT_OK,
             "(#t #f)\n");
  CHECK_EVAL(a,
             "(list (<? d '() '(1)) (<? d '(1) #f) (<? d #f #t) (<? d #t #\\a)"
             "      (<? d #\\a \"a\") (<? d \"a\" 'a) (<? d 'a 1)"
             "      (<? d 1 #(1)) (<? d #(1) #u8(1)))",
             SCHEME_RESULT_OK, "(#t #t #t #t #t #t #t #t #t)\n");
  CHECK_EVAL(a,
             "(list (<? d 1 2 3) (<? d 1 3 2) (<=? d 1 1 2) (>? d 3 2 1)"
             "      (>=? d 2 2 1) (=? d '(1 \"a\") '(1 \"a\") '(1 \"a\"))"
             "      (<? d 1 1.0) (<? d 1.0 1) (<? d -0.0 0.0) (=? d 1 1.0))",
             SCHEME_RESULT_OK, "(#t #f #t #t #t #t #t #f #t #f)\n");
  CHECK_EVAL(a,
             "(list (<? d '(1 2) '(1 3)) (<? d '(1 2) '(1 2 0))"
             "      (<? d #(9) #(1 1)) (<? d #(1 2) #(1 3))"
             "      (<? d 'abc 'abd) (<? d 1+2i 1+3i) (<? d \"B\" \"a\"))",
             SCHEME_RESULT_OK, "(#t #t #t #t #t #t #t)\n");
  CHECK_EVAL(a,
             "(map (lambda (x y) (comparator-if<=> x y 'less 'same 'more))"
             "     '(1 2 3) '(2 2 2))",
             SCHEME_RESULT_OK, "(less same more)\n");
  CHECK_EVAL(
      a,
      "(let ((c (make-comparator string? string-ci=? string-ci<?"
      "                          string-ci-hash)))"
      "  (list (=? c \"ABC\" \"abc\") (comparator-if<=> c \"a\" \"B\" 1 2 3)"
      "        (= (comparator-hash c \"ABC\") (comparator-hash c \"abc\"))"
      "        (comparator-ordered? c) (comparator-hashable? c)))",
      SCHEME_RESULT_OK, "(#t 1 #t #t #t)\n");
  CHECK_EVAL(a,
             "(let ((c (make-comparator number? = #f #f)))"
             "  (list (comparator-ordered? c) (comparator-hashable? c)"
             "        (guard (e (#t (error-object-message e))) (<? c 1 2))))",
             SCHEME_RESULT_OK, "(#f #f \"comparator: no ordering\")\n");
  CHECK_EVAL(a,
             "(let ((c (make-comparator #t #t (lambda (x y) (< x y)) #f)))"
             "  (list (comparator-test-type c 'x) (=? c 1 1) (=? c 1 2)))",
             SCHEME_RESULT_OK, "(#t #t #f)\n");
  CHECK_EVAL(
      a,
      "(let* ((n (make-comparator exact-integer? = < number-hash))"
      "       (p (make-pair-comparator n n))"
      "       (l (make-list-comparator n list? null? car cdr))"
      "       (v (make-vector-comparator n vector? vector-length"
      "                                  vector-ref)))"
      "  (list (comparator-test-type p '(1 . 2))"
      "        (comparator-test-type p '(1 . x)) (<? p '(1 . 2) '(1 . 3))"
      "        (<? p '(2 . 0) '(1 . 3)) (=? p '(1 . 2) '(1 . 2))"
      "        (<? l '(1 2) '(1 2 3)) (<? l '(2) '(1 9)) (=? l '() '())"
      "        (comparator-test-type l '(1 x)) (<? v #(5) #(1 1))"
      "        (=? v #(1 2) #(1 2)) (comparator-check-type v #(1))"
      "        (= (comparator-hash l '(1 2)) (comparator-hash l '(1 2)))))",
      SCHEME_RESULT_OK, "(#t #f #t #f #t #t #f #t #f #t #t #t #t)\n");
  CHECK_EVAL_HAS(a,
                 "(comparator-check-type (make-default-comparator) 1)"
                 "(comparator-check-type"
                 " (make-comparator string? string=? string<? string-hash) 1)",
                 SCHEME_RESULT_ERROR, "comparator-check-type: not of the type");
  CHECK_EVAL(
      a,
      "(list (= (number-hash 1) (number-hash 1.0))"
      "      (= (number-hash 1/2) (number-hash 0.5))"
      "      (= (default-hash 2) (default-hash 2.0))"
      "      (= (char-ci-hash #\\A) (char-ci-hash #\\a))"
      "      (= (string-ci-hash \"Hello\") (string-ci-hash \"hELLO\"))"
      "      (= (string-hash \"a\") (string-hash \"b\"))"
      "      (= (default-hash '(1 #(2) \"x\")) (default-hash"
      "                                         (list 1 (vector 2) \"x\")))"
      "      (exact-integer? (symbol-hash 'a))"
      "      (< -1 (hash-salt) (hash-bound))"
      "      (= (string-hash \"a\" 7) (string-hash \"a\")))",
      SCHEME_RESULT_OK, "(#t #t #t #t #t #f #t #t #t #t)\n");
  CHECK_EVAL(a,
             "(list (=? (make-eq-comparator) 'a 'a)"
             "      (=? (make-eqv-comparator) 1.5 1.5)"
             "      (=? (make-equal-comparator) \"x\" \"x\")"
             "      (=? (make-eq-comparator) (list 1) (list 1)))",
             SCHEME_RESULT_OK, "(#t #t #t #f)\n");
  /* A registered comparator orders its type, after the standard ones. */
  CHECK_EVAL(a,
             "(define-record-type box (make-box v) box? (v unbox))"
             "(comparator-register-default!"
             "  (make-comparator box? (lambda (a b) (= (unbox a) (unbox b)))"
             "    (lambda (a b) (< (unbox a) (unbox b))) (lambda (b) 0)))"
             "(list (<? d (make-box 1) (make-box 2)) (=? d (make-box 1)"
             "      (make-box 1)) (<? d #u8() (make-box 0))"
             "      (=? d (list (make-box 3)) (list (make-box 3))))",
             SCHEME_RESULT_OK, "(#t #t #t #t)\n");
  scheme_instance_free(a);
}

static void test_tables(scheme_instance *a) {
  CHECK_EVAL(
      a,
      "(define t (make-hash-table (make-default-comparator)))"
      "(hash-table-set! t 'a 1 \"b\" 2 '(c) 3)"
      "(list (hash-table-ref t 'a) (hash-table-ref t \"b\")"
      "      (hash-table-ref t (list 'c)) (hash-table-size t)"
      "      (hash-table-contains? t 'z) (hash-table-exists? t 'a)"
      "      (hash-table-ref/default t 'z 'none)"
      "      (hash-table-ref t 'z (lambda () 'failed))"
      "      (hash-table-ref t 'a (lambda () 'failed) (lambda (v) (* v 10)))"
      "      (hash-table? t) (hash-table? 1) (hash-table-mutable? t)"
      "      (hash-table-empty? t))",
      SCHEME_RESULT_OK, "(1 2 3 3 #f #t none failed 10 #t #f #t #f)\n");
  CHECK_EVAL_HAS(a, "(hash-table-ref t 'z)", SCHEME_RESULT_ERROR,
                 "hash-table-ref: no value for the key z");
  CHECK_EVAL(
      a,
      "(list (hash-table-delete! t 'a 'z \"b\") (hash-table-size t)"
      "      (hash-table-intern! t 'n (lambda () 5))"
      "      (hash-table-intern! t 'n (lambda () 6))"
      "      (begin (hash-table-update! t 'n (lambda (v) (+ v 1)))"
      "             (hash-table-ref t 'n))"
      "      (begin (hash-table-update!/default t 'm (lambda (v) (+ v 1))"
      "                                         0)"
      "             (hash-table-ref t 'm))"
      "      (begin (hash-table-update! t 'k (lambda (v) (list v))"
      "                                 (lambda () 'new))"
      "             (hash-table-ref t 'k)))",
      SCHEME_RESULT_OK, "(2 1 5 5 6 1 (new))\n");
  CHECK_EVAL(
      a,
      "(define u (hash-table (make-default-comparator) 1 'one 2 'two"
      "                      3 'three))"
      "(list (hash-table-mutable? u) (sorted-keys u)"
      "      (list-sort (hash-table-values u))"
      "      (call-with-values (lambda () (hash-table-entries u))"
      "        (lambda (ks vs) (map (lambda (k v) (eq? (hash-table-ref u k)"
      "                                                v)) ks vs)))"
      "      (hash-table-find (lambda (k v) (and (even? k) v)) u"
      "                       (lambda () 'no))"
      "      (hash-table-find (lambda (k v) #f) u (lambda () 'no))"
      "      (hash-table-count (lambda (k v) (odd? k)) u)"
      "      (list-sort (hash-table-map->list (lambda (k v) (* k k)) u))"
      "      (hash-table-fold (lambda (k v acc) (+ k acc)) 0 u)"
      "      (hash-table-fold u (lambda (k v acc) (+ k acc)) 100))",
      SCHEME_RESULT_OK,
      "(#f (1 2 3) (one three two) (#t #t #t) two no 2 (1 4 9) 6 "
      "106)\n");
  CHECK_EVAL_HAS(a, "(hash-table-set! u 4 'four)", SCHEME_RESULT_ERROR,
                 "hash-table-set!: the hash table is immutable");
  CHECK_EVAL_HAS(a, "(hash-table (make-default-comparator) 1 'a 1 'b)",
                 SCHEME_RESULT_ERROR, "hash-table: a key given twice 1");
  CHECK_EVAL(a,
             "(define c (hash-table-copy u #t))"
             "(hash-table-map! (lambda (k v) (+ k 100)) c)"
             "(hash-table-prune! (lambda (k v) (= k 2)) c)"
             "(list (hash-table-mutable? c) (list-sort (hash-table->alist c))"
             "      (hash-table-mutable? (hash-table-copy c))"
             "      (hash-table-size (hash-table-empty-copy c))"
             "      (hash-table-mutable? (hash-table-empty-copy u)))",
             SCHEME_RESULT_OK, "(#t ((1 . 101) (3 . 103)) #f 0 #t)\n");
  CHECK_EVAL(
      a,
      "(define m (hash-table-map (lambda (v) (symbol->string v))"
      "                          (make-default-comparator) u))"
      "(list (hash-table-ref m 3)"
      "      (hash-table=? (make-default-comparator) u (hash-table-copy u))"
      "      (hash-table=? (make-default-comparator) u c))",
      SCHEME_RESULT_OK, "(\"three\" #t #f)\n");
  CHECK_EVAL(a,
             "(define (from l) (alist->hash-table l (make-default-comparator)))"
             "(define (alist t) (list-sort (hash-table->alist t)))"
             "(list (alist (hash-table-union! (from '((1 . a) (2 . b)))"
             "                                (from '((2 . x) (3 . c)))))"
             "      (alist (hash-table-intersection! (from '((1 . a) (2 . b)))"
             "                                       (from '((2 . x)))))"
             "      (alist (hash-table-difference! (from '((1 . a) (2 . b)))"
             "                                     (from '((2 . x)))))"
             "      (alist (hash-table-xor! (from '((1 . a) (2 . b)))"
             "                              (from '((2 . x) (3 . c)))))"
             "      (alist (from '((1 . first) (1 . second)))))",
             SCHEME_RESULT_OK,
             "(((1 . a) (2 . b) (3 . c)) ((2 . b)) ((1 . a)) ((1 . a) (3 . c)) "
             "((1 . first)))\n");
  CHECK_EVAL(a,
             "(define f (hash-table-unfold (lambda (k) (> k 5))"
             "  (lambda (k) (values k (* k k))) (lambda (k) (+ k 1)) 1"
             "  (make-default-comparator) 32))"
             "(list (hash-table-size f) (hash-table-ref f 5)"
             "      (call-with-values (lambda () (hash-table-pop! f))"
             "        (lambda (k v) (= v (* k k))))"
             "      (hash-table-size f)"
             "      (begin (hash-table-clear! f) (hash-table-size f)))",
             SCHEME_RESULT_OK, "(5 25 #t 4 0)\n");
  CHECK_EVAL_HAS(a, "(hash-table-pop! f)", SCHEME_RESULT_ERROR,
                 "hash-table-pop!: the hash table is empty");
  /* Tables by predicate, with the hash functions they imply. */
  CHECK_EVAL(
      a,
      "(define s (make-hash-table string=?))"
      "(define ci (make-hash-table string-ci=?))"
      "(define e (make-hash-table equal?))"
      "(define v (make-hash-table eqv?))"
      "(define q (make-hash-table eq? 100 'weak-keys))"
      "(define h (make-hash-table = (lambda (x) (exact (floor x)))))"
      "(hash-table-set! s \"k\" 1) (hash-table-set! ci \"Key\" 2)"
      "(hash-table-set! e '(1 #(2)) 3) (hash-table-set! v 1.5 4)"
      "(hash-table-set! v (expt 2 100) 5) (hash-table-set! q 'x 6)"
      "(hash-table-set! h 2 7)"
      "(list (hash-table-ref s (string #\\k)) (hash-table-ref ci \"KEY\")"
      "      (hash-table-ref e (list 1 (vector 2)))"
      "      (hash-table-ref v (/ 3. 2)) (hash-table-ref v (expt 2 100))"
      "      (hash-table-ref q 'x) (hash-table-ref h 2.0)"
      "      (eq? (hash-table-equivalence-function q) eq?)"
      "      (eq? (hash-table-hash-function s) string-hash))",
      SCHEME_RESULT_OK, "(1 2 3 4 5 6 7 #t #t)\n");
  CHECK_EVAL_HAS(a, "(make-hash-table char=?)", SCHEME_RESULT_ERROR,
                 "make-hash-table: no hash function for");
  CHECK_EVAL(a,
             "(list (= (hash \"x\") (hash \"x\" 10)) (= (hash-by-identity 'a)"
             "      (hash-by-identity 'a)) (= (string-ci-hash \"A\")"
             "      (string-ci-hash \"a\")))",
             SCHEME_RESULT_OK, "(#t #t #t)\n");
}

/*
 * Keys of eq? and eqv? tables that the collector moves are found again
 * after it did, also when a table grows and shrinks meanwhile.
 */
static void test_moving_keys(scheme_instance *a) {
  CHECK_EVAL(
      a,
      "(define keys (let loop ((k 0) (l '()))"
      "  (if (< k 2000) (loop (+ k 1) (cons (list k) l)) l)))"
      "(define t (make-hash-table eq?))"
      "(define w (make-hash-table eqv?))"
      "(for-each (lambda (k) (hash-table-set! t k (car k))"
      "                      (hash-table-set! w k (car k))"
      "                      (garbage 10))"
      "          keys)"
      "(garbage 100000)"
      "(list (hash-table-size t)"
      "      (let loop ((l keys) (ok 0))"
      "        (if (null? l) ok"
      "            (loop (cdr l) (if (and (eqv? (hash-table-ref t (car l)"
      "                                          (lambda () #f))"
      "                                         (caar l))"
      "                                   (eqv? (hash-table-ref/default"
      "                                          w (car l) #f)"
      "                                         (caar l)))"
      "                              (+ ok 1) ok))))"
      "      (hash-table-contains? t (list 1))"
      "      (begin (for-each (lambda (k) (when (even? (car k))"
      "                                     (hash-table-delete! t k)))"
      "                       keys)"
      "             (garbage 10000)"
      "             (hash-table-size t))"
      "      (hash-table-ref t (list-ref keys 1) (lambda () 'gone))"
      "      (hash-table-ref t (list-ref keys 0) (lambda () 'gone)))",
      SCHEME_RESULT_OK, "(2000 2000 #f 1000 gone 1999)\n");
}

/* Keys that became old move again at major collections. */
static void test_old_keys(scheme_instance *a) {
  CHECK_EVAL(
      a,
      "(define (all-found? t keys)"
      "  (let loop ((l keys))"
      "    (or (null? l) (and (eqv? (hash-table-ref/default t (car l) #f)"
      "                             (caar l))"
      "                       (loop (cdr l))))))"
      "(define (make-keys from n) (let loop ((k from) (l '()))"
      "  (if (< k (+ from n)) (loop (+ k 1) (cons (list k) l)) l)))"
      "(define old-keys (make-keys 0 1000))"
      "(define t (make-hash-table eq?))"
      "(for-each (lambda (k) (hash-table-set! t k (car k))) old-keys)"
      "(garbage 200000)"
      "(define before (all-found? t old-keys))"
      "(define young-keys (make-keys 1000 1000))"
      "(for-each (lambda (k) (hash-table-set! t k (car k)) (garbage 5))"
      "          young-keys)"
      "(define live (let loop ((k 0) (l '()))"
      "  (if (< k 3000) (loop (+ k 1) (cons (make-vector 2000 k) l)) l)))"
      "(set! live #f)"
      "(garbage 100000)"
      "(list before (all-found? t old-keys) (all-found? t young-keys)"
      "      (hash-table-size t)"
      "      (hash-table-contains? t (list 1)))",
      SCHEME_RESULT_OK, "(#t #t #t 2000 #f)\n");
}

/* Deleted keys are not kept alive, however often keys come and go. */
static void test_churn(void) {
  scheme_instance *a = with_tables(&(scheme_config){.memory_limit = 16 << 20},
                                   "(import (scheme base) (srfi 125))");
  CHECK_EVAL(a,
             "(define t (make-hash-table eq?))"
             "(let loop ((k 0)) (when (< k 300000)"
             "  (let ((key (make-vector 8 k)))"
             "    (hash-table-set! t key k) (hash-table-delete! t key))"
             "  (loop (+ k 1))))"
             "(hash-table-size t)",
             SCHEME_RESULT_OK, "0\n");
  scheme_instance_free(a);
}

static void test_srfi_69(void) {
  scheme_instance *a = with_tables(
      NULL, "(import (scheme base) (srfi 69))"
            "(define t (make-hash-table))"
            "(hash-table-set! t '(1) 'a) (hash-table-set! t \"s\" 'b)");
  CHECK_EVAL(a,
             "(list (hash-table-ref t (list 1)) (hash-table-ref t \"s\")"
             "      (hash-table-ref t 'none (lambda () 'thunk))"
             "      (hash-table-fold t (lambda (k v acc) (+ acc 1)) 0)"
             "      (hash-table-exists? t \"s\"))",
             SCHEME_RESULT_OK, "(a b thunk 2 #t)\n");
  CHECK_EVAL(a,
             "(define c (hash-table-copy t))"
             "(hash-table-set! c 'new 1)"
             "(define m (alist->hash-table '((x . 1) (y . 2))))"
             "(hash-table-merge! m (alist->hash-table '((y . 20) (z . 30))))"
             "(list (hash-table-size c) (hash-table-size t)"
             "      (hash-table-ref m 'y) (hash-table-ref m 'z)"
             "      (< (hash \"abc\" 10) 10) (< (string-hash \"abc\" 7) 7)"
             "      (= (string-ci-hash \"ABC\" 7) (string-ci-hash \"abc\" 7))"
             "      (< (hash-by-identity 'q 3) 3)"
             "      (begin (hash-table-walk m (lambda (k v) (set! c v))) #t)"
             "      (hash-table-ref/default (make-hash-table eq?) 1 'd))",
             SCHEME_RESULT_OK, "(3 2 20 30 #t #t #t #t #t d)\n");
  scheme_instance_free(a);
}

/* The limits of the instance hold for what the libraries do. */
static void test_instance_limits(void) {
  scheme_config config = {.step_limit = 200000};
  scheme_instance *a = with_tables(&config, HELPERS);
  CHECK_EVAL_HAS(a,
                 "(define t (make-hash-table equal?))"
                 "(let loop ((k 0)) (hash-table-set! t k k) (loop (+ k 1)))",
                 SCHEME_RESULT_STEP_LIMIT, "step limit reached");
  CHECK_EVAL(a, "(hash-table-ref t 1)", SCHEME_RESULT_OK, "1\n");
  scheme_instance_free(a);

  scheme_config small = {.memory_limit = 4 << 20};
  scheme_instance *b = with_tables(&small, HELPERS);
  CHECK_EVAL(b,
             "(let ((t (make-hash-table eqv?)))"
             "  (let loop ((k 0)) (hash-table-set! t k (make-vector 10 k))"
             "    (loop (+ k 1))))",
             SCHEME_RESULT_OUT_OF_MEMORY, "out of memory");
  CHECK_EVAL(b,
             "(define t (make-hash-table eqv?)) (hash-table-set! t 'x 1)"
             "(hash-table-ref t 'x)",
             SCHEME_RESULT_OK, "1\n");
  scheme_instance_free(b);
}

/*
 * Runs a program with a collection at every allocation, which moves every
 * key that can move, and checks what it printed.
 */
static void check_stressed(const char *program, const char *expected) {
  scheme_gc *gc = scheme_gc_new();
  scheme_value ports[2] = {scheme_false(), scheme_false()};
  SCHEME_GC_PROTECT_ARRAY(gc, ports);
  scheme_vm *vm = NULL;
  CHECK(scheme_open_input_utf8(gc, (const uint8_t *)program, strlen(program),
                               &ports[0]) == SCHEME_OK);
  CHECK(scheme_open_output_string(gc, &ports[1]) == SCHEME_OK);
  CHECK(scheme_vm_new(gc, ports[0], ports[1], ports[1], &vm) == SCHEME_OK);
  scheme__modules *m = scheme__modules_new(vm);
  CHECK(m != NULL);
  char *message;
  CHECK(scheme__modules_add(m, scheme_hash_tables(), &message) == SCHEME_OK);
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
  check_stressed(
      "(import (scheme base) (scheme write) (srfi 125))"
      "(define keys (let loop ((k 0) (l '()))"
      "  (if (< k 40) (loop (+ k 1) (cons (vector k) l)) l)))"
      "(define t (make-hash-table eq?))"
      "(define e (make-hash-table equal?))"
      "(for-each (lambda (k) (hash-table-set! t k (vector-ref k 0))"
      "                      (hash-table-set! e k (vector-ref k 0)))"
      "          keys)"
      "(write (map (lambda (k) (hash-table-ref t k)) (list-tail keys 35)))"
      "(write (hash-table-ref e (vector 3)))"
      "(write (hash-table-delete! t (car keys) (cadr keys)))"
      "(write (hash-table-size t))",
      "(4 3 2 1 0)32"
      "38");
}

/* (hash-tables) is (srfi 125) and (srfi 128) under another name. */
static void test_alias(void) {
  scheme_instance *a =
      with_tables(NULL, "(import (scheme base) (srfi 125) (srfi 128)"
                        "        (prefix (hash-tables) h:))");
  CHECK_EVAL(a,
             "(define t (h:make-hash-table (h:make-default-comparator)))"
             "(h:hash-table-set! t 'k 1)"
             "(list (eq? h:hash-table-ref hash-table-ref)"
             "      (eq? h:default-hash default-hash) (h:hash-table-ref t 'k)"
             "      (h:comparator-if<=> 1 2 'less 'same 'more)"
             "      (< -1 (h:hash-salt) (h:hash-bound)))",
             SCHEME_RESULT_OK, "(#t #t 1 less #t)\n");
  scheme_instance_free(a);
}

int main(void) {
  test_alias();
  test_comparators();
  scheme_instance *a = with_tables(NULL, HELPERS);
  test_tables(a);
  test_moving_keys(a);
  test_old_keys(a);
  scheme_instance_free(a);
  test_srfi_69();
  test_churn();
  test_instance_limits();
  test_stress();
  return CHECK_DONE();
}
