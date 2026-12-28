#include "check.h"
#include "scheme.h"

#include <stdio.h>
#include <stdlib.h>
#include <threads.h>

/* Output collected by write_output. */
typedef struct {
  char text[4096];
  size_t len;
} output;

static bool write_output(void *data, scheme_stream stream, const char *text,
                         size_t len) {
  (void)stream;
  output *out = data;
  if (len > sizeof(out->text) - 1 - out->len)
    len = sizeof(out->text) - 1 - out->len;
  memcpy(out->text + out->len, text, len);
  out->len += len;
  out->text[out->len] = '\0';
  return true;
}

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

static void test_basics(void) {
  scheme_instance *a = scheme_instance_new(NULL);
  CHECK(a != NULL);
  CHECK_EVAL(a, "(+ 1 2)", SCHEME_RESULT_OK, "3\n");
  CHECK_EVAL(a, "(define x 5) (* x x)", SCHEME_RESULT_OK, "25\n");
  CHECK_EVAL(a, "x", SCHEME_RESULT_OK, "5\n");
  CHECK_EVAL(a, "(values 1 \"two\")", SCHEME_RESULT_OK, "1\n\"two\"\n");
  CHECK_EVAL(a, "(if #f #f)", SCHEME_RESULT_OK, "");
  CHECK_EVAL(a, "", SCHEME_RESULT_OK, "");
  CHECK_EVAL(a, "(car 1)", SCHEME_RESULT_ERROR,
             "1:1: error: car: wrong type of argument 1");
  CHECK_EVAL(a, "(raise 'oops)", SCHEME_RESULT_ERROR,
             "uncaught exception: oops");
  CHECK_EVAL_HAS(a, "(if)", SCHEME_RESULT_ERROR, "syntax error");
  CHECK_EVAL(a, "(+ 1", SCHEME_RESULT_ERROR, "1:1: unexpected end of input");
  /* The forms before the failing one stay in effect. */
  CHECK_EVAL(a, "(define y 1) (car '()) (define y 2)", SCHEME_RESULT_ERROR,
             "1:14: error: car: wrong type of argument ()");
  CHECK_EVAL(a, "y", SCHEME_RESULT_OK, "1\n");
  /* A result without text_out. */
  CHECK_EQ_INT(scheme_instance_eval(a, "(car 1)", 7, NULL),
               SCHEME_RESULT_ERROR);

  /* Instances share nothing. */
  scheme_instance *b = scheme_instance_new(NULL);
  CHECK(b != NULL);
  CHECK_EVAL_HAS(b, "x", SCHEME_RESULT_ERROR, "unbound variable");
  CHECK_EVAL(b, "(define (car x) 'mine) (car '(1))", SCHEME_RESULT_OK,
             "mine\n");
  CHECK_EVAL(a, "(car '(1))", SCHEME_RESULT_OK, "1\n");
  scheme_instance_free(b);
  scheme_instance_free(a);
  scheme_instance_free(NULL);
}

static void test_output(void) {
  output out = {"", 0};
  scheme_config config = {0};
  config.write = write_output;
  config.data = &out;
  scheme_instance *a = scheme_instance_new(&config);
  CHECK_EVAL(a, "(display \"hello\") (newline) (write 'x (current-error-port))",
             SCHEME_RESULT_OK, "");
  CHECK_EQ_BYTES(out.text, out.len, "hello\nx");
  CHECK_EVAL(a, "(read-char)", SCHEME_RESULT_OK, "#<eof>\n");
  scheme_instance_free(a);

  /* Output beyond the limit ends the evaluation. */
  out.len = 0;
  config.output_limit = 100;
  a = scheme_instance_new(&config);
  CHECK_EVAL(a,
             "(let loop ((k 0)) (write-string \"0123456789\") "
             "(flush-output-port) (loop (+ k 1)))",
             SCHEME_RESULT_OUTPUT_LIMIT, "output limit reached");
  CHECK_EQ_INT(out.len, 100);
  /* The limit is per evaluation. */
  CHECK_EVAL(a, "(display 1) (flush-output-port)", SCHEME_RESULT_OK, "");
  CHECK_EQ_INT(out.len, 101);
  scheme_instance_free(a);
}

static void test_capabilities(void) {
  scheme_instance *a = scheme_instance_new(NULL);
  CHECK_EVAL_HAS(a, "(open-input-file \"/etc/passwd\")", SCHEME_RESULT_ERROR,
                 "file access is not permitted");
  CHECK_EVAL_HAS(a, "(file-exists? \"/etc/passwd\")", SCHEME_RESULT_ERROR,
                 "file access is not permitted");
  CHECK_EVAL_HAS(a, "(delete-file \"/tmp/nothing\")", SCHEME_RESULT_ERROR,
                 "file access is not permitted");
  CHECK_EVAL_HAS(a, "(with-output-to-file \"/tmp/x\" (lambda () 1))",
                 SCHEME_RESULT_ERROR, "file access is not permitted");
  CHECK_EVAL_HAS(a, "(load \"/etc/passwd\")", SCHEME_RESULT_ERROR,
                 "file access is not permitted");
  CHECK_EVAL_HAS(a, "(include \"/etc/passwd\")", SCHEME_RESULT_ERROR,
                 "file access is not permitted");
  CHECK_EVAL_HAS(a, "(import (some library))", SCHEME_RESULT_ERROR,
                 "library not found");
  CHECK_EVAL_HAS(a, "(get-environment-variable \"HOME\")", SCHEME_RESULT_ERROR,
                 "access to the environment is not permitted");
  CHECK_EVAL_HAS(a, "(get-environment-variables)", SCHEME_RESULT_ERROR,
                 "access to the environment is not permitted");
  CHECK_EVAL_HAS(a, "(command-line)", SCHEME_RESULT_ERROR,
                 "the command line is not permitted");
  CHECK_EVAL_HAS(a, "(exit 3)", SCHEME_RESULT_ERROR, "exit is not permitted");
  CHECK_EVAL_HAS(a, "(emergency-exit)", SCHEME_RESULT_ERROR,
                 "exit is not permitted");
  CHECK_EVAL_HAS(a, "(current-second)", SCHEME_RESULT_ERROR,
                 "the clock is not permitted");
  CHECK_EVAL_HAS(a, "(current-jiffy)", SCHEME_RESULT_ERROR,
                 "the clock is not permitted");
  /* The program can handle the refusal. */
  CHECK_EVAL(a, "(guard (e (#t 'refused)) (open-input-file \"/etc/passwd\"))",
             SCHEME_RESULT_OK, "refused\n");
  /* The standard libraries can be imported, but their procedures refuse. */
  CHECK_EVAL_HAS(a, "(import (scheme time)) (current-second)",
                 SCHEME_RESULT_ERROR, "the clock is not permitted");
  scheme_instance_free(a);

  scheme_config config = {0};
  config.capabilities = SCHEME_ALLOW_PROCESS | SCHEME_ALLOW_TIME;
  a = scheme_instance_new(&config);
  CHECK_EVAL(a, "(real? (current-second))", SCHEME_RESULT_OK, "#t\n");
  CHECK_EVAL(a, "(command-line)", SCHEME_RESULT_OK, "()\n");
  CHECK_EVAL(a, "(exit 3)", SCHEME_RESULT_EXIT, "exit");
  CHECK_EQ_INT(scheme_instance_exit_code(a), 3);
  CHECK_EVAL_HAS(a, "(open-input-file \"/etc/passwd\")", SCHEME_RESULT_ERROR,
                 "file access is not permitted");
  scheme_instance_free(a);
}

static void test_memory_limit(void) {
  scheme_config config = {0};
  config.memory_limit = 1;
  CHECK(scheme_instance_new(&config) == NULL);

  config.memory_limit = 16 << 20;
  scheme_instance *a = scheme_instance_new(&config);
  CHECK(a != NULL);
  static const char *const hogs[] = {
      "(let loop ((l '())) (loop (cons l l)))",
      "(make-vector 100000000 0)",
      "(make-string 100000000)",
      "(make-bytevector 100000000)",
      "(let loop ((s \"x\")) (loop (string-append s s)))",
      "(let loop ((v (vector))) (loop (vector v v v v v v v v)))",
      "(let ((p (open-output-string)))"
      "  (let loop () (write-string \"0123456789abcdef\" p) (loop)))",
      "(let ((p (open-output-bytevector)))"
      "  (let loop () (write-u8 1 p) (loop)))",
      "(let loop ((l '())) (loop (cons (list->string (make-list 1000 #\\a)) "
      "l)))",
      "(define (deep n) (+ 1 (deep n))) (deep 1)",
      "(define t (make-list 1000000 1)) (let loop ((l t)) (loop (append l "
      "l)))",
  };
  for (size_t k = 0; k < sizeof(hogs) / sizeof(*hogs); k++) {
    CHECK_EVAL(a, hogs[k], SCHEME_RESULT_OUT_OF_MEMORY, "out of memory");
    /* The instance goes on. */
    CHECK_EVAL(a, "(length (make-list 1000 0))", SCHEME_RESULT_OK, "1000\n");
  }
  /* Even a handler cannot keep the program going. */
  CHECK_EVAL(a, "(guard (e (#t 'caught)) (make-vector 100000000 0))",
             SCHEME_RESULT_OUT_OF_MEMORY, "out of memory");
  scheme_instance_free(a);

  /* Writing collects what died before, which deep data needs room for. */
  output out = {0};
  config.memory_limit = 1680 << 10;
  config.write = write_output;
  config.data = &out;
  a = scheme_instance_new(&config);
  CHECK_EVAL(a,
             "(define (deep n) (let loop ((k 0) (acc '()))"
             "  (if (= k n) acc (loop (+ k 1) (list acc)))))"
             "(define d (deep 15000))"
             "(vector-length (make-vector 40000 0))"
             "(write d) 'ok",
             SCHEME_RESULT_OK, "ok\n");
  scheme_instance_free(a);
  /* So does a string port the writing grows. */
  config.memory_limit = 1410 << 10;
  a = scheme_instance_new(&config);
  CHECK_EVAL(a,
             "(define s (make-string 60000 #\\a))"
             "(define g (make-list 50000 0)) (set! g #f)"
             "(define p (open-output-string))"
             "(write s p) (string-length (get-output-string p))",
             SCHEME_RESULT_OK, "60002\n");
  scheme_instance_free(a);
}

static void test_step_limit(void) {
  scheme_config config = {0};
  config.step_limit = 100000;
  scheme_instance *a = scheme_instance_new(&config);
  static const char *const loops[] = {
      "(let loop () (loop))",
      "(define (f) (f)) (f)",
      "(define (g) (+ 1 (g))) (g)",
      "(do () (#f))",
      "(guard (e (#t (let loop () (loop)))) (raise 1))",
      "(let ((k #f)) (call/cc (lambda (c) (set! k c))) (k 1))",
      "(define (h . x) (apply h x)) (h)",
      "(let loop () (dynamic-wind (lambda () #f) loop (lambda () #f)))",
      "(for-each (lambda (x) x) (let ((l (list 1))) (set-cdr! l l) l))",
  };
  for (size_t k = 0; k < sizeof(loops) / sizeof(*loops); k++) {
    char *text;
    scheme_result r =
        scheme_instance_eval(a, loops[k], strlen(loops[k]), &text);
    /* Some loops use up the stack first. */
    CHECK(r == SCHEME_RESULT_STEP_LIMIT || r == SCHEME_RESULT_ERROR);
    /* With the calls that were running after a line break. */
    if (r == SCHEME_RESULT_STEP_LIMIT)
      CHECK(strncmp(text, "step limit reached", 18) == 0 &&
            (text[18] == '\0' || text[18] == '\n'));
    free(text);
  }
  CHECK_EVAL(a, "(let loop () (loop))", SCHEME_RESULT_STEP_LIMIT,
             "step limit reached");
  /* The limit is per evaluation, and the handler cannot catch it. */
  CHECK_EVAL(a, "(guard (e (#t 'caught)) (let loop () (loop)))",
             SCHEME_RESULT_STEP_LIMIT, "step limit reached");
  CHECK_EVAL(a, "(let loop ((k 0)) (if (< k 1000) (loop (+ k 1)) k))",
             SCHEME_RESULT_OK, "1000\n");
  scheme_instance_free(a);
}

static void test_time_limit(void) {
  scheme_config config = {0};
  config.time_limit = 0.2;
  scheme_instance *a = scheme_instance_new(&config);
  CHECK_EVAL(a, "(let loop () (loop))", SCHEME_RESULT_TIMEOUT,
             "time limit reached");
  CHECK_EVAL(a, "(+ 1 2)", SCHEME_RESULT_OK, "3\n");
  scheme_instance_free(a);
}

static int interrupt_later(void *arg) {
  thrd_sleep(&(struct timespec){.tv_nsec = 100000000}, NULL);
  scheme_instance_interrupt(arg);
  return 0;
}

static void test_interrupt(void) {
  scheme_instance *a = scheme_instance_new(NULL);
  thrd_t t;
  CHECK_EQ_INT(thrd_create(&t, interrupt_later, a), thrd_success);
  CHECK_EVAL(a, "(let loop ((k 0)) (loop (+ k 1)))", SCHEME_RESULT_INTERRUPTED,
             "interrupted");
  thrd_join(t, NULL);
  CHECK_EVAL(a, "(+ 1 2)", SCHEME_RESULT_OK, "3\n");
  scheme_instance_free(a);
}

static void test_limits(void) {
  scheme_config config = {0};
  config.number_bits = 4096;
  scheme_instance *a = scheme_instance_new(&config);
  CHECK_EVAL(a, "(exact->inexact (expt 2 999))", SCHEME_RESULT_OK,
             "5.357543035931337e300\n");
  CHECK_EVAL_HAS(a, "(expt 2 100000)", SCHEME_RESULT_ERROR, "restriction");
  CHECK_EVAL_HAS(a, "(let loop ((n 2)) (loop (* n n)))", SCHEME_RESULT_ERROR,
                 "restriction");
  CHECK_EVAL_HAS(a, "(* (expt 2 3000) (expt 2 3000))", SCHEME_RESULT_ERROR,
                 "restriction");
  CHECK_EVAL(a, "(string-length (number->string (expt 7 1000)))",
             SCHEME_RESULT_OK, "846\n");
  CHECK_EVAL(a,
             "(string-length (number->string (string->number "
             "(make-string 1000 #\\9))))",
             SCHEME_RESULT_OK, "1000\n");
  CHECK_EVAL_HAS(a, "(string->number (make-string 2000 #\\9))",
                 SCHEME_RESULT_ERROR, "restriction");
  /* Within the limit, comparisons and conversions need larger temporaries. */
  CHECK_EVAL(a, "(< (/ (expt 3 2000) (expt 2 3000)) (expt 2 4000))",
             SCHEME_RESULT_OK, "#t\n");
  CHECK_EVAL(a, "(exact->inexact (/ (expt 3 2500) (expt 2 3900)))",
             SCHEME_RESULT_OK, "6111582935814934000.0\n");
  CHECK_EVAL(a, "(log (expt 2 4000))", SCHEME_RESULT_OK, "2772.588722239781\n");
  scheme_instance_free(a);

  config = (scheme_config){0};
  config.stack_limit = 10000;
  a = scheme_instance_new(&config);
  CHECK_EVAL_HAS(a, "(define (f n) (+ 1 (f n))) (f 1)", SCHEME_RESULT_ERROR,
                 "error");
  CHECK_EVAL(a, "(+ 1 2)", SCHEME_RESULT_OK, "3\n");
  scheme_instance_free(a);
}

/* Procedures that terminate on circular data. */
static void test_circular(void) {
  scheme_config config = {0};
  config.step_limit = 1000000;
  config.memory_limit = 32 << 20;
  scheme_instance *a = scheme_instance_new(&config);
  CHECK_EVAL(a,
             "(define c (list 1 2 3)) (set-cdr! (cddr c) c)"
             "(define v (vector 1 2)) (vector-set! v 0 v)",
             SCHEME_RESULT_OK, "");
  static const char *const uses[] = {
      "(length c)",
      "(list-copy c)",
      "(append c '(1))",
      "(reverse c)",
      "(list->vector c)",
      "(list->string c)",
      "(apply + c)",
      "(map + c)",
      "(memq 'x c)",
      "(assq 'x c)",
      "(member 'x c)",
      "(assoc 'x c)",
      "(list? c)",
      "(equal? c c)",
      "(equal? c (cdddr c))",
      "(equal? v v)",
      "(list-ref c 1000000000000)",
      "(list-tail c 1000000000000)",
      "(write c)",
      "(display v)",
      "(string-append)",
      "(vector->list v)",
      "(eval c (interaction-environment))",
      "(for-each - c)",
      "(vector-map + v)",
      "(string-for-each - \"ab\" \"c\")",
      "(write-simple c)",
      "(error \"circular\" c v)",
      "(raise c)",
      "(eval '(quasiquote #0=(a . #0#)) (interaction-environment))",
      "(eval '(lambda () (begin . #0=(1 . #0#))) (interaction-environment))",
      "(eval '(lambda () . #0=(1 . #0#)) (interaction-environment))",
      "(define-syntax m (syntax-rules () ((_ . #0=(x . #0#)) 1)))",
      ("(define-syntax m (syntax-rules () ((_ x ...) '(x ...)))) "
       "(eval '(m . #0=(1 2 . #0#)) (interaction-environment))"),
  };
  for (size_t k = 0; k < sizeof(uses) / sizeof(*uses); k++) {
    char *text;
    scheme_result r = scheme_instance_eval(a, uses[k], strlen(uses[k]), &text);
    CHECK(r != SCHEME_RESULT_OUT_OF_MEMORY);
    free(text);
  }
  CHECK_EVAL(a, "(car (list-tail c 1000000000001))", SCHEME_RESULT_OK, "3\n");
  CHECK_EVAL(a, "(list-ref c 1000000000002)", SCHEME_RESULT_OK, "1\n");
  CHECK_EVAL(a, "(equal? c (cdddr c))", SCHEME_RESULT_OK, "#t\n");
  CHECK_EVAL(a,
             "(let ((p (list 1 2)) (o (open-output-string))) "
             "(set-cdr! (cdr p) p) (write-simple p o) (get-output-string o))",
             SCHEME_RESULT_OK, "\"#0=(1 2 . #0#)\"\n");
  CHECK_EVAL_HAS(a, "(error \"circular\" c)", SCHEME_RESULT_ERROR, "circular");
  /* Endless expansion ends with the steps or the memory. */
  const char *endless =
      "(let () (define-syntax n (syntax-rules () ((_) (n)))) (n))";
  char *text;
  scheme_result r = scheme_instance_eval(a, endless, strlen(endless), &text);
  CHECK(r == SCHEME_RESULT_STEP_LIMIT || r == SCHEME_RESULT_OUT_OF_MEMORY);
  free(text);
  scheme_instance_free(a);
}

/* Programs that once went wrong. */
static void test_regressions(void) {
  scheme_config config = {0};
  config.step_limit = 10000000;
  config.memory_limit = 64 << 20;
  scheme_instance *a = scheme_instance_new(&config);
  /* A loop that a closure refers to before its definition. */
  CHECK_EVAL(a,
             "(define (f) (define x (list (lambda () (b 0)))) "
             "(define (b n) (if (> n 0) (b (- n 1)) 'done)) (b 3) "
             "((car x))) (f)",
             SCHEME_RESULT_OK, "done\n");
  CHECK_EVAL(a,
             "(define (g) (define x (list (lambda () b))) "
             "(define (b n) (if (> n 0) (b (- n 1)) 'done)) (b 3) "
             "(procedure? ((car x)))) (g)",
             SCHEME_RESULT_OK, "#t\n");
  /* apply with a long list moves the stack while it spreads the list. */
  CHECK_EVAL(a, "(apply + (make-list 100000 1))", SCHEME_RESULT_OK, "100000\n");
  CHECK_EVAL(a, "(apply max (vector->list (make-vector 50000 7)))",
             SCHEME_RESULT_OK, "7\n");
  /* Closed standard ports open again for the next evaluation. */
  CHECK_EVAL(a, "(close-port (current-output-port))", SCHEME_RESULT_OK, "");
  CHECK_EVAL(a, "(close-port (current-input-port))", SCHEME_RESULT_OK, "");
  CHECK_EVAL(a, "(display 1) (read-char)", SCHEME_RESULT_OK, "#<eof>\n");
  /* A parameterized port does not outlive an escape. */
  CHECK_EVAL_HAS(a,
                 "(parameterize ((current-output-port "
                 "(open-output-string))) (car '()))",
                 SCHEME_RESULT_ERROR, "error");
  CHECK_EVAL(a, "(eq? (current-output-port) (current-output-port))",
             SCHEME_RESULT_OK, "#t\n");
  /* The implementation's own variables, which the compiler trusts. */
  CHECK_EVAL_HAS(a, "(vector-set! (car %libraries) 1 42)", SCHEME_RESULT_ERROR,
                 "unbound variable %libraries");
  CHECK_EVAL_HAS(a, "(%set-handlers! 5)", SCHEME_RESULT_ERROR,
                 "unbound variable %set-handlers!");
  CHECK_EVAL_HAS(a, "(eval '%libraries (interaction-environment))",
                 SCHEME_RESULT_ERROR, "unbound variable %libraries");
  /* Nor can a program name a file it did not open in its errors. */
  CHECK_EVAL_HAS(a,
                 "(%compile-next (open-input-string \"(car 1)\")"
                 " (interaction-environment) \"other.scm\")",
                 SCHEME_RESULT_ERROR, "unbound variable %compile-next");
  CHECK_EVAL_HAS(a, "(eval '%compile-next (scheme-report-environment 5))",
                 SCHEME_RESULT_ERROR, "unbound variable %compile-next");
  CHECK_EVAL(a, "(guard (e (#t 'handled)) (raise 1))", SCHEME_RESULT_OK,
             "handled\n");
  /* What a compiled program never got to run changes nothing. */
  CHECK_EVAL_HAS(a, "(eval '(begin (raise 'boom) (define car 1)))",
                 SCHEME_RESULT_ERROR, "boom");
  CHECK_EVAL(a, "(car '(1 2))", SCHEME_RESULT_OK, "1\n");
  CHECK_EVAL_HAS(a,
                 "(raise 'boom) (define-library (half) (export x)"
                 " (import (scheme base)) (begin (define x 42)))",
                 SCHEME_RESULT_ERROR, "boom");
  CHECK_EVAL_HAS(a,
                 "(begin (raise 'boom) (define-library (half) (export x)"
                 " (import (scheme base)) (begin (define x 42))))",
                 SCHEME_RESULT_ERROR, "boom");
  CHECK_EVAL_HAS(a, "(import (half))", SCHEME_RESULT_ERROR,
                 "library not found");
  CHECK_EVAL(a,
             "(define-library (half) (export x) (import (scheme base))"
             " (begin (define x 42)))"
             "(import (half)) x",
             SCHEME_RESULT_OK, "42\n");
  /* A datum label too large for a table. */
  CHECK_EVAL_HAS(a, "'#18446744073709551615=(1)", SCHEME_RESULT_ERROR, "label");
  /* Case mappings that change the length in bytes. */
  CHECK_EVAL(a, "(string-downcase \"\xC4\xB0\")", SCHEME_RESULT_OK,
             "\"i\xCC\x87\"\n");
  CHECK_EVAL(a, "(string-upcase \"\xEF\xAC\x80x\")", SCHEME_RESULT_OK,
             "\"FFX\"\n");
  CHECK_EVAL(a, "(string-foldcase \"\xC3\x9F\")", SCHEME_RESULT_OK, "\"ss\"\n");
  CHECK_EVAL(a, "(string-ci=? \"STRASSE\" \"stra\xC3\x9F\x65\")",
             SCHEME_RESULT_OK, "#t\n");
  CHECK_EVAL(a, "(expt 0 0.0)", SCHEME_RESULT_OK, "1.0\n");
  CHECK_EVAL(a, "(exact (floor (log (expt 10 400))))", SCHEME_RESULT_OK,
             "921\n");
  CHECK_EVAL(a, "(log (- (expt 10 400)))", SCHEME_RESULT_OK,
             "921.0340371976182+3.141592653589793i\n");
  scheme_instance_free(a);
}

static void test_failed_compilation(void) {
  scheme_instance *a = scheme_instance_new(NULL);
  /* A form that fails to compile changes no definition. */
  CHECK_EVAL_HAS(a,
                 "(begin (define-syntax car (syntax-rules () ((_ x) 'macro))) "
                 "(if))",
                 SCHEME_RESULT_ERROR, "syntax error");
  CHECK_EVAL(a, "(car '(1 2))", SCHEME_RESULT_OK, "1\n");
  CHECK_EVAL(a, "(define-syntax m (syntax-rules () ((_) 1)))", SCHEME_RESULT_OK,
             "");
  CHECK_EVAL_HAS(a, "(begin (define-syntax m (syntax-rules () ((_) 2))) (if))",
                 SCHEME_RESULT_ERROR, "syntax error");
  CHECK_EVAL(a, "(m)", SCHEME_RESULT_OK, "1\n");
  /* Nor a variable, which gets its cell when the definition compiles. */
  CHECK_EVAL_HAS(a, "(begin (define list 7) (if))", SCHEME_RESULT_ERROR,
                 "syntax error");
  CHECK_EVAL(a, "(list 1 2)", SCHEME_RESULT_OK, "(1 2)\n");
  CHECK_EVAL_HAS(a, "(define (f) (g)) (begin (define (g) 1) (if))",
                 SCHEME_RESULT_ERROR, "syntax error");
  CHECK_EVAL_HAS(a, "(f)", SCHEME_RESULT_ERROR, "unbound variable");
  CHECK_EVAL(a, "(define (g) 2) (f)", SCHEME_RESULT_OK, "2\n");
  /* The same through eval. */
  CHECK_EVAL(a,
             "(guard (e (#t 'failed)) (eval '(begin (define-syntax cdr "
             "(syntax-rules () ((_ x) 'macro))) (if)) "
             "(interaction-environment)))",
             SCHEME_RESULT_OK, "failed\n");
  CHECK_EVAL(a, "(cdr '(1 2))", SCHEME_RESULT_OK, "(2)\n");
  scheme_instance_free(a);
}

static void test_small_heap(void) {
  /* Garbage born old, such as the input port of each evaluation and its
     code, goes in time under a small limit. */
  scheme_config config = {.memory_limit = 2 << 20};
  scheme_instance *a = scheme_instance_new(&config);
  CHECK(a != NULL);
  const char *program = "(define (f x) (lambda () x)) ((f 1))";
  for (int k = 0; k < 2000; k++) {
    char *text;
    scheme_result r = scheme_instance_eval(a, program, strlen(program), &text);
    free(text);
    if (r != SCHEME_RESULT_OK) {
      CHECK_EQ_INT(r, SCHEME_RESULT_OK);
      fprintf(stderr, "  in round %d\n", k);
      break;
    }
  }
  scheme_instance_free(a);

  /* What an instance holds, without garbage. */
  a = scheme_instance_new(NULL);
  CHECK_EVAL(a, "(define v #f)", SCHEME_RESULT_OK, "");
  size_t before = scheme_instance_memory(a);
  CHECK(before > 0);
  CHECK_EVAL(a, "(define v (make-vector 100000 0)) (make-vector 100000 0) 1",
             SCHEME_RESULT_OK, "1\n");
  size_t held = scheme_instance_memory(a);
  CHECK(held >= before + 100000 * sizeof(void *));
  CHECK(held < before + 2 * 100000 * sizeof(void *));
  CHECK_EVAL(a, "(define v #f)", SCHEME_RESULT_OK, "");
  CHECK_EQ_INT(scheme_instance_memory(a), before);
  scheme_instance_free(a);

  /* A host's own key of the hash of names. */
  scheme_config keyed = {.hash_key = {1, 2}};
  a = scheme_instance_new(&keyed);
  CHECK_EVAL(a, "(eq? 'name (string->symbol \"name\"))", SCHEME_RESULT_OK,
             "#t\n");
  scheme_instance_free(a);
}

static bool host_add(scheme_call *call, void *data) {
  int64_t sum = *(int64_t *)data;
  for (size_t k = 0; k < scheme_call_arg_count(call); k++) {
    int64_t n;
    if (!scheme_call_arg_integer(call, k, &n)) {
      scheme_call_fail(call, "expected integers");
      return false;
    }
    sum += n;
  }
  return scheme_call_return_integer(call, sum);
}

static bool host_greet(scheme_call *call, void *data) {
  (void)data;
  size_t len;
  const char *name = scheme_call_arg_string(call, 0, &len);
  if (name == NULL)
    return false;
  char text[100];
  int n = snprintf(text, sizeof(text), "hello, %s", name);
  return scheme_call_return_string(call, text, (size_t)n);
}

static bool host_bad_text(scheme_call *call, void *data) {
  (void)data;
  CHECK(!scheme_call_return_string(call, "\xFF", 1));
  return scheme_call_return_string(call, "ok", 2);
}

static bool host_inspect(scheme_call *call, void *data) {
  (void)data;
  bool b;
  double d;
  scheme_kind kind = scheme_call_arg_kind(call, 0);
  if (kind == SCHEME_KIND_BOOLEAN && scheme_call_arg_boolean(call, 0, &b))
    scheme_call_return_boolean(call, !b);
  else if (kind == SCHEME_KIND_REAL && scheme_call_arg_real(call, 0, &d))
    return scheme_call_return_real(call, d * 2);
  else if (kind != SCHEME_KIND_OTHER)
    return scheme_call_return_integer(call, (int64_t)kind);
  return true;
}

static bool host_reenter(scheme_call *call, void *data) {
  char *text;
  scheme_result r = scheme_instance_eval(data, "1", 1, &text);
  free(text);
  scheme_call_return_boolean(call, r == SCHEME_RESULT_ERROR);
  return true;
}

static void test_traces(void) {
  scheme_config config = {0};
  config.step_limit = 100000;
  scheme_instance *a = scheme_instance_new(&config);
  /* A call in tail position, as of h, leaves no entry. */
  CHECK_EVAL(a,
             "(define (f x) (car x))\n"
             "(define (g x) (+ 1 (f x)))\n"
             "(define (h x) (g x))\n"
             "(list (h 5))",
             SCHEME_RESULT_ERROR,
             "1:15: error: car: wrong type of argument 5\n"
             "  1:15: in f\n"
             "  2:20: in g\n"
             "  4:7: at top level");
  /* Where it was raised, though a guard raises it again. */
  CHECK_EVAL(a,
             "(define (k) (list (raise 'boom)))\n"
             "(guard (e (#f 1)) (list (k)))",
             SCHEME_RESULT_ERROR,
             "uncaught exception: boom\n"
             "  1:19: in k\n"
             "  2:25: in a lambda\n"
             "  2:1: at top level");
  CHECK_EVAL(a, "(guard (e (#t 1)) (list (g 5)))", SCHEME_RESULT_OK, "1\n");
  /* A top-level form alone, which the position tells already. */
  CHECK_EVAL(a, "(car 1)", SCHEME_RESULT_ERROR,
             "1:1: error: car: wrong type of argument 1");
  /* Recursion repeats an entry, and deep recursion is cut short. */
  CHECK_EVAL(a,
             "(define (r n) (if (= n 0) (car n) (+ 1 (r (- n 1)))))\n"
             "(r 50)",
             SCHEME_RESULT_ERROR,
             "1:27: error: car: wrong type of argument 0\n"
             "  1:27: in r\n"
             "  1:40: in r, 50 times");
  CHECK_EVAL(a,
             "(define (p n) (if (= n 0) (car n) (+ 1 (q (- n 1)))))\n"
             "(define (q n) (+ 1 (p n)))\n"
             "(p 30)",
             SCHEME_RESULT_ERROR,
             "1:27: error: car: wrong type of argument 0\n"
             "  1:27: in p\n  2:20: in q\n  1:40: in p\n"
             "  the 2 lines above, 30 times");
  /* A cycle of three, and one that only begins again at the end. */
  CHECK_EVAL(a,
             "(define (a n) (if (= n 0) (car n) (+ 1 (b n))))\n"
             "(define (b n) (+ 1 (c n)))\n"
             "(define (c n) (+ 1 (a (- n 1))))\n"
             "(list (a 10))",
             SCHEME_RESULT_ERROR,
             "1:27: error: car: wrong type of argument 0\n"
             "  1:27: in a\n  3:20: in c\n  2:20: in b\n  1:40: in a\n"
             "  the 3 lines above, 10 times\n"
             "  4:7: at top level");
  CHECK_EVAL(a, "(list (q 5))", SCHEME_RESULT_ERROR,
             "1:27: error: car: wrong type of argument 0\n"
             "  1:27: in p\n  2:20: in q\n  1:40: in p\n"
             "  the 2 lines above, 5 times\n"
             "  2:20: in q\n"
             "  1:7: at top level");
  /* A cycle that holds recursion of its own. */
  CHECK_EVAL(a,
             "(define (a n k)\n"
             "  (if (= n 0) (car '())\n"
             "      (if (> k 0) (+ 1 (a n (- k 1))) (+ 1 (b (- n 1))))))\n"
             "(define (b n) (+ 1 (a n 2)))\n"
             "(list (b 100))",
             SCHEME_RESULT_ERROR,
             "2:15: error: car: wrong type of argument ()\n"
             "  2:15: in a\n  4:20: in b\n  3:44: in a\n  3:24: in a, 2 times\n"
             "  the 3 lines above, 100 times\n"
             "  4:20: in b\n"
             "  5:7: at top level");
  /* A cycle that begins the 20th entry is kept whole. */
  char program[2048];
  size_t len = 0;
  for (int k = 0; k < 17; k++)
    len += (size_t)snprintf(program + len, sizeof(program) - len,
                            "(define (f%d) (+ 1 (f%d)))\n", k, k + 1);
  snprintf(program + len, sizeof(program) - len,
           "(define (f17) (car 0))\n"
           "(define (p n) (if (= n 0) (+ 1 (f0)) (+ 1 (q (- n 1)))))\n"
           "(define (r n) (if (= n 0) (p 4) (+ 1 (r (- n 1)))))\n"
           "(list (r 7))");
  CHECK_EVAL_HAS(a, program, SCHEME_RESULT_ERROR,
                 "  1:19: in f0\n  19:32: in p\n  2:20: in q\n"
                 "  19:43: in p\n  the 2 lines above, 4 times\n"
                 "  and 8 more calls");
  /* Where a limit stopped the program. */
  CHECK_EVAL_HAS(a, "(define (s) (+ 1 (s)))\n(s)", SCHEME_RESULT_STEP_LIMIT,
                 "step limit reached\n  1:18: in s, ");
  CHECK_EVAL(a, "(define (l) (l))\n(list (l))", SCHEME_RESULT_STEP_LIMIT,
             "step limit reached\n  1:13: in l\n  2:7: at top level");
  scheme_instance_free(a);

  /* Running out of memory tells no more, for hosts that match the text. */
  config.step_limit = 0;
  config.memory_limit = 1 << 20;
  a = scheme_instance_new(&config);
  CHECK(a != NULL);
  CHECK_EVAL(a, "(define (m n) (cons 1 (m (+ n 1))))\n(m 0)",
             SCHEME_RESULT_OUT_OF_MEMORY, "out of memory");
  scheme_instance_free(a);
}

/* Traces through files in dir, which name the files other than the text. */
static void test_trace_files(const char *dir) {
  scheme_config config = {0};
  config.capabilities = SCHEME_ALLOW_FILES;
  scheme_instance *a = scheme_instance_new(&config);
  char program[1024], expected[2048];
  snprintf(program, sizeof(program),
           "(include \"%s/trace/util.scm\")\n"
           "(load \"%s/trace/inc.scm\")\n"
           "(define (run x) (list (inc x)))\n"
           "(list (run 5))",
           dir, dir);
  snprintf(expected, sizeof(expected),
           "%s/trace/util.scm:2:8: error: car: wrong type of argument 5\n"
           "  %s/trace/util.scm:2:8: in helper\n"
           "  %s/trace/inc.scm:2:9: in inc\n"
           "  3:23: in run\n"
           "  4:7: at top level",
           dir, dir, dir);
  CHECK_EVAL(a, program, SCHEME_RESULT_ERROR, expected);
  /* Syntax and read errors in files. */
  static const char *const cases[][2] = {
      {"(include \"%s/trace/bad.scm\")",
       "%s/trace/bad.scm:3:1: syntax error: bad conditional: (if)"},
      {"(load \"%s/trace/bad.scm\")",
       "%s/trace/bad.scm:3:1: error: bad conditional (if)"},
      {"(load \"%s/trace/unclosed.scm\")",
       "%s/trace/unclosed.scm:2:1: error: unexpected end of input"},
  };
  for (size_t k = 0; k < sizeof(cases) / sizeof(*cases); k++) {
    snprintf(program, sizeof(program), cases[k][0], dir);
    snprintf(expected, sizeof(expected), cases[k][1], dir);
    CHECK_EVAL(a, program, SCHEME_RESULT_ERROR, expected);
  }
  scheme_instance_free(a);
}

static void test_host_procedures(void) {
  scheme_instance *a = scheme_instance_new(NULL);
  int64_t base = 100;
  CHECK(scheme_instance_define(a, "add", 0, SIZE_MAX, host_add, &base));
  CHECK(scheme_instance_define(a, "greet", 1, 1, host_greet, NULL));
  CHECK(scheme_instance_define(a, "bad-text", 0, 0, host_bad_text, NULL));
  CHECK(!scheme_instance_define(a, "\xC3", 0, 0, host_bad_text, NULL));
  CHECK(scheme_instance_define(a, "inspect", 1, 1, host_inspect, NULL));
  CHECK(scheme_instance_define(a, "reenter", 0, 0, host_reenter, a));
  CHECK(!scheme_instance_define(a, "bad", 2, 1, host_add, NULL));
  CHECK_EVAL(a, "(add 1 2 3)", SCHEME_RESULT_OK, "106\n");
  CHECK_EVAL(a, "(bad-text)", SCHEME_RESULT_OK, "\"ok\"\n");
  CHECK_EVAL(a, "(add (expt 2 61) (expt 2 61))", SCHEME_RESULT_OK,
             "4611686018427388004\n");
  CHECK_EVAL(a, "(add 1 'x)", SCHEME_RESULT_ERROR,
             "1:1: error: add: expected integers 1 x");
  CHECK_EVAL(a, "(add (expt 2 64))", SCHEME_RESULT_ERROR,
             "1:1: error: add: expected integers 18446744073709551616");
  CHECK_EVAL(a, "(greet \"world\")", SCHEME_RESULT_OK, "\"hello, world\"\n");
  CHECK_EVAL(a, "(greet 1)", SCHEME_RESULT_ERROR,
             "1:1: error: greet: host procedure failed 1");
  CHECK_EVAL_HAS(a, "(greet)", SCHEME_RESULT_ERROR, "expected 1 argument");
  CHECK_EVAL(a, "(inspect #f)", SCHEME_RESULT_OK, "#t\n");
  CHECK_EVAL(a, "(inspect 1.5)", SCHEME_RESULT_OK, "3.0\n");
  CHECK_EVAL(a, "(inspect 1/2)", SCHEME_RESULT_OK, "1.0\n");
  CHECK_EVAL(a, "(inspect 7)", SCHEME_RESULT_OK, "2\n");
  CHECK_EVAL(a, "(inspect \"s\")", SCHEME_RESULT_OK, "4\n");
  CHECK_EVAL(a, "(inspect 'x)", SCHEME_RESULT_OK, "");
  CHECK_EVAL(a, "(map greet '(\"a\" \"b\"))", SCHEME_RESULT_OK,
             "(\"hello, a\" \"hello, b\")\n");
  CHECK_EVAL(a, "(reenter)", SCHEME_RESULT_OK, "#t\n");
  scheme_instance_free(a);
}

static int run_instance(void *arg) {
  int *result = arg;
  scheme_config config = {0};
  config.memory_limit = 64 << 20;
  scheme_instance *a = scheme_instance_new(&config);
  if (a == NULL)
    return 0;
  char *text;
  const char *program =
      "(define (fib n) (if (< n 2) n (+ (fib (- n 1)) (fib (- n 2)))))"
      "(fib 22)";
  if (scheme_instance_eval(a, program, strlen(program), &text) ==
          SCHEME_RESULT_OK &&
      strcmp(text, "17711\n") == 0)
    *result = 1;
  free(text);
  scheme_instance_free(a);
  return 0;
}

static void test_threads(void) {
  enum { THREADS = 4 };
  thrd_t threads[THREADS];
  int results[THREADS] = {0};
  for (int k = 0; k < THREADS; k++)
    CHECK_EQ_INT(thrd_create(&threads[k], run_instance, &results[k]),
                 thrd_success);
  for (int k = 0; k < THREADS; k++) {
    thrd_join(threads[k], NULL);
    CHECK_EQ_INT(results[k], 1);
  }
}

/*
 * An evaluation that fails inside parameterize leaves the parameters as
 * they were before it, without running the after thunks of dynamic-wind.
 */
static void test_parameters_after_failure(void) {
  scheme_config config = {.step_limit = 100000, .memory_limit = 8 << 20};
  scheme_instance *a = scheme_instance_new(&config);
  CHECK_EVAL(a,
             "(define p (make-parameter 1)) (define q (make-parameter 'a))"
             "(define ran '()) (define n 0) (define (t) (set! n (+ n 1)))",
             SCHEME_RESULT_OK, "");
  CHECK_EVAL_HAS(a, "(parameterize ((p 2)) (car '()))", SCHEME_RESULT_ERROR,
                 "car");
  CHECK_EVAL(a, "(p)", SCHEME_RESULT_OK, "1\n");
  CHECK_EVAL_HAS(a,
                 "(parameterize ((p 2) (q 'b))"
                 "  (dynamic-wind (lambda () #f)"
                 "    (lambda () (parameterize ((p 3)) (raise 'x)))"
                 "    (lambda () (set! ran 'after))))",
                 SCHEME_RESULT_ERROR, "x");
  CHECK_EVAL(a, "(list (p) (q) ran)", SCHEME_RESULT_OK, "(1 a ())\n");
  CHECK_EVAL(a, "(parameterize ((p 4)) (let loop () (loop)))",
             SCHEME_RESULT_STEP_LIMIT, "step limit reached");
  CHECK_EVAL(a, "(p)", SCHEME_RESULT_OK, "1\n");
  CHECK_EVAL(a,
             "(parameterize ((p 5))"
             "  (let loop ((l '())) (loop (cons (make-vector 100) l))))",
             SCHEME_RESULT_OUT_OF_MEMORY, "out of memory");
  CHECK_EVAL(a, "(p)", SCHEME_RESULT_OK, "1\n");
  /* The same thunk before and after is not taken for parameterize. */
  CHECK_EVAL(a, "(dynamic-wind t (lambda () n) t) n", SCHEME_RESULT_OK, "2\n");
  CHECK_EVAL_HAS(a, "(dynamic-wind t (lambda () (car '())) t)",
                 SCHEME_RESULT_ERROR, "car");
  CHECK_EVAL(a, "n", SCHEME_RESULT_OK, "3\n");
  /* A continuation from such an evaluation sets the parameter again. */
  CHECK_EVAL_HAS(a,
                 "(define k #f)"
                 "(parameterize ((p 6))"
                 "  (set! ran (call/cc (lambda (c) (set! k c) 'first)))"
                 "  (if (eq? ran 'first) (car '()) (p)))",
                 SCHEME_RESULT_ERROR, "car");
  CHECK_EVAL(a, "(p)", SCHEME_RESULT_OK, "1\n");
  CHECK_EVAL(a, "(k 'again)", SCHEME_RESULT_OK, "6\n");
  CHECK_EVAL(a, "(p)", SCHEME_RESULT_OK, "1\n");
  scheme_instance_free(a);
}

int main(int argc, char **argv) {
  test_basics();
  test_output();
  test_capabilities();
  test_memory_limit();
  test_step_limit();
  test_time_limit();
  test_interrupt();
  test_limits();
  test_circular();
  test_regressions();
  test_failed_compilation();
  test_traces();
  /* The directory of the programs, from the build. */
  if (argc > 1)
    test_trace_files(argv[1]);
  test_small_heap();
  test_host_procedures();
  test_parameters_after_failure();
  test_threads();
  return CHECK_DONE();
}
