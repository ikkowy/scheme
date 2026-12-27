#include "builtins.h"
#include "check.h"
#include "error_object.h"
#include "printer.h"
#include "str.h"
#include "vm.h"

#include <stdlib.h>

static scheme_gc *gc;
static scheme_vm *vm;
/* The machine's current output port, and that of a fresh machine. */
static scheme_value ports[2];

#define DEFAULT_STACK_LIMIT ((size_t)1 << 24)

static void write_text(scheme_value port, const char *text) {
  CHECK_EQ_INT(scheme_write_utf8(gc, port, (const uint8_t *)text, strlen(text)),
               SCHEME_OK);
}

static void write_position(scheme_value port, scheme_lexer_position p) {
  if (p.line != 0) {
    char text[64];
    snprintf(text, sizeof(text), "%zu:%zu: ", p.line, p.column);
    write_text(port, text);
  }
}

/* Describes the outcome of an evaluation the way the REPL does. */
static void describe(scheme_value port, scheme_status s, scheme_value result,
                     const scheme_syntax_error *e) {
  if (s == SCHEME_OK) {
    size_t n = scheme_vm_value_count(result);
    if (n == 1 && scheme_is_unspecified(result))
      return;
    for (size_t k = 0; k < n; k++) {
      if (k > 0)
        write_text(port, " ");
      scheme_write(gc, scheme_vm_value(result, k), port, SCHEME_WRITE);
    }
  } else if (s == SCHEME_ERROR_SYNTAX) {
    write_position(port, e->position);
    write_text(port, "syntax error: ");
    write_text(port, e->message);
    write_text(port, ": ");
    scheme_write(gc, e->form, port, SCHEME_WRITE);
  } else if (s == SCHEME_ERROR_UNCAUGHT) {
    scheme_value obj = scheme_vm_raised(vm);
    if (scheme_is_error_object(obj)) {
      write_position(port, scheme_error_object_position(obj));
      write_text(port, "error: ");
      scheme_write(gc, scheme_error_object_message(obj), port, SCHEME_DISPLAY);
      scheme_value l = scheme_error_object_irritants(obj);
      for (; scheme_is_pair(l); l = scheme_cdr(l)) {
        write_text(port, " ");
        scheme_write(gc, scheme_car(l), port, SCHEME_WRITE);
      }
    } else {
      write_text(port, "raised: ");
      scheme_write(gc, obj, port, SCHEME_WRITE);
    }
  } else if (s == SCHEME_EXIT) {
    char text[32];
    snprintf(text, sizeof(text), "exit %d", scheme_vm_exit_code(vm));
    write_text(port, text);
  } else {
    char text[32];
    snprintf(text, sizeof(text), "status %d", (int)s);
    write_text(port, text);
  }
}

/* Evaluates the forms of text in turn, stopping at the first failure. */
static scheme_status eval_text(const char *text, size_t len,
                               scheme_value *result,
                               scheme_syntax_error *error) {
  scheme_value port, form = scheme_false(), value = scheme_unspecified();
  CHECK_EQ_INT(scheme_open_input_utf8(gc, (const uint8_t *)text, len, &port),
               SCHEME_OK);
  SCHEME_GC_PROTECT(gc, port);
  SCHEME_GC_PROTECT(gc, form);
  SCHEME_GC_PROTECT(gc, value);
  scheme_status s = SCHEME_OK;
  for (;;) {
    scheme_source_map *map = scheme_source_map_new(gc);
    CHECK(map != NULL);
    s = scheme_read(gc, port, map, &form, NULL);
    if (s == SCHEME_OK && !scheme_is_eof(form))
      s = scheme_vm_eval(vm, form, map, &value, error);
    scheme_source_map_free(map);
    if (s != SCHEME_OK || scheme_is_eof(form))
      break;
  }
  *result = value;
  SCHEME_GC_UNPROTECT(gc, value);
  SCHEME_GC_UNPROTECT(gc, form);
  SCHEME_GC_UNPROTECT(gc, port);
  return s;
}

static void check_eval(int line, const char *text, const char *expected) {
  scheme_value result, out;
  scheme_syntax_error error;
  /* Opened first, so that nothing moves before the result is written. */
  CHECK_EQ_INT(scheme_open_output_string(gc, &out), SCHEME_OK);
  SCHEME_GC_PROTECT(gc, out);
  scheme_status s = eval_text(text, strlen(text), &result, &error);
  describe(out, s, result, &error);
  const scheme__port *p = scheme__port_of(out);
  check_count++;
  if (p->len != strlen(expected) ||
      (p->len > 0 && memcmp(p->buffer, expected, p->len) != 0)) {
    check_failures++;
    fprintf(stderr,
            "%s:%d: FAILED: %s\n  gave \"%.*s\"\n"
            "  expected \"%s\"\n",
            __FILE__, line, text, (int)p->len, (const char *)p->buffer,
            expected);
  }
  SCHEME_GC_UNPROTECT(gc, out);
}

#define EVAL(text, expected) check_eval(__LINE__, text, expected)

static void test_core_forms(void) {
  EVAL("42", "42");
  EVAL("\"text\"", "\"text\"");
  EVAL("'sym", "sym");
  EVAL("'(1 . 2)", "(1 . 2)");
  EVAL("#(1 2)", "#(1 2)");
  EVAL("(if #t 1 2)", "1");
  EVAL("(if #f 1 2)", "2");
  EVAL("(if '() 1 2)", "1");
  EVAL("(if #f #f)", "");
  EVAL("(define x 10) x", "10");
  EVAL("(define x 10) (set! x (+ x 1)) x", "11");
  EVAL("(define (sq x) (* x x)) (sq 7)", "49");
  EVAL("((lambda (a b) (- a b)) 10 3)", "7");
  EVAL("((lambda args args) 1 2 3)", "(1 2 3)");
  EVAL("((lambda (a . rest) (list a rest)) 1 2 3)", "(1 (2 3))");
  EVAL("((lambda (a . rest) rest) 1)", "()");
  EVAL("(begin 1 2 3)", "3");
  EVAL("(begin)", "");
  EVAL("(begin (define y 5)) y", "5");
  EVAL("(define (f) (define a 1) (define (g) (+ a 1)) (g)) (f)", "2");
  EVAL("(define (f) (begin (define a 2)) (* a 3)) (f)", "6");
  /* Parameters and keywords may shadow each other. */
  EVAL("((lambda (if) (if 1)) (lambda (x) (+ x 1)))", "2");
  EVAL("(define (f quote) '1) (f -)", "-1");
}

static void test_closures(void) {
  EVAL("(define (counter)"
       "  (define n 0)"
       "  (lambda () (set! n (+ n 1)) n))"
       "(define c (counter))"
       "(c) (c) (c)",
       "3");
  EVAL("(define (adder n) (lambda (x) (+ x n)))"
       "(list ((adder 1) 10) ((adder 2) 10))",
       "(11 12)");
  /* Two closures share an assigned variable. */
  EVAL("(define (pair)"
       "  (define v 0)"
       "  (cons (lambda () v) (lambda (x) (set! v x))))"
       "(define p (pair))"
       "((cdr p) 7)"
       "((car p))",
       "7");
  /* A captured parameter that is assigned. */
  EVAL("(define (f x) (define (get) x) (set! x (* x 2)) (get)) (f 21)", "42");
  /* Deeply nested capture. */
  EVAL("(define (f a) (lambda (b) (lambda (c) (lambda (d)"
       "  (list a b c d)))))"
       "((((f 1) 2) 3) 4)",
       "(1 2 3 4)");
  /* Mutual recursion of internal definitions. */
  EVAL("(define (parity n)"
       "  (define (ev? n) (if (= n 0) #t (od? (- n 1))))"
       "  (define (od? n) (if (= n 0) #f (ev? (- n 1))))"
       "  (ev? n))"
       "(list (parity 10) (parity 7))",
       "(#t #f)");
}

static void test_errors(void) {
  EVAL("undefined-variable", "error: unbound variable undefined-variable");
  EVAL("(set! undefined-variable 1)",
       "1:1: error: unbound variable undefined-variable");
  EVAL("(define (f) (define a b) (define b 1) a) (f)",
       "1:23: error: variable used before its definition b");
  EVAL("(define (f) (define (g) b) (define a (g)) (define b 1) a) (f)",
       "1:25: error: variable used before its definition b");
  EVAL("(5 1)", "1:1: error: not a procedure 5");
  EVAL("((lambda (x) x))", "1:1: error: procedure: expected 1 argument, got 0");
  EVAL("(define (f a b) a) (f 1)",
       "1:20: error: f: expected 2 arguments, got 1 1");
  EVAL("((lambda (a . b) a))",
       "1:1: error: procedure: expected at least 1 argument, got 0");
  EVAL("(car)", "1:1: error: car: expected 1 argument, got 0");
  EVAL("(make-list)",
       "1:1: error: make-list: expected 1 to 2 arguments, got 0");
  EVAL("(car 5)", "1:1: error: car: wrong type of argument 5");
  EVAL("(vector-ref (vector 1 2) 2)",
       "1:1: error: vector-ref: argument out of range 2");
  EVAL("(/ 1 0)", "1:1: error: /: division by zero 1 0");
  /* The position of a failing call inside a procedure. */
  EVAL("(define (f x)\n  (car x))\n(f 1)",
       "2:3: error: car: wrong type of argument 1");
  /* A failing tail call. */
  EVAL("(define (f x)\n  (vector-ref x 0))\n(f 1)",
       "2:3: error: vector-ref: wrong type of argument 1");
  /* Code without positions reports where it was called from. */
  EVAL("(define (f l)\n  (+ 1 (map car l)))\n(f '(1))",
       "2:8: error: car: wrong type of argument 1");
  EVAL("(error \"something failed\" 1 \"two\" 'three)",
       "1:1: error: something failed 1 \"two\" three");
  EVAL("(define (f) (error \"inner\")) (+ 1 (f))", "1:13: error: inner");
  EVAL("(raise 42)", "raised: 42");
  EVAL("(raise (list 1 2))", "raised: (1 2)");
  EVAL("(error 'not-a-string)",
       "1:1: error: error: wrong type of argument not-a-string");
  /* Literals are immutable. */
  EVAL("(set-car! '(1 2) 3)",
       "1:1: error: set-car!: object is immutable (1 2)");
  EVAL("(string-set! \"abc\" 0 #\\x)",
       "1:1: error: string-set!: object is immutable \"abc\"");
  EVAL("(vector-set! #(1 2) 0 3)",
       "1:1: error: vector-set!: object is immutable #(1 2)");
  EVAL("(define (f) '(a (b))) (set-car! (cadr (f)) 1)",
       "1:23: error: set-car!: object is immutable (b)");
  EVAL("(define l (list 1 2)) (set-car! l 3) l", "(3 2)");
  /* The machine works on after errors. */
  EVAL("(+ 1 2)", "3");
}

static void test_syntax_errors(void) {
  EVAL("(if)", "1:1: syntax error: bad conditional: (if)");
  EVAL("(define (f) (lambda))",
       "1:13: syntax error: bad lambda expression: (lambda)");
  EVAL("\n  (quote)", "2:3: syntax error: bad quotation: (quote)");
  EVAL("(lambda (x x) x)",
       "1:1: syntax error: duplicate parameter: (lambda (x x) x)");
  EVAL("(lambda (1) 1)",
       "1:1: syntax error: parameter is not an identifier: (lambda (1) 1)");
  EVAL("(define)", "1:1: syntax error: bad definition: (define)");
  EVAL("(define if 1)",
       "1:1: syntax error: cannot define a keyword: (define if 1)");
  EVAL("(set! if 1)",
       "1:1: syntax error: cannot assign a keyword: (set! if 1)");
  EVAL("(+ 1 if)", "1:6: syntax error: keyword used as an expression: if");
  EVAL("()", "syntax error: empty combination: ()");
  EVAL("(+ 1 (define x 2))",
       "1:6: syntax error: definition in expression context: "
       "(define x 2)");
  EVAL("(lambda () (+ 1 2) (define x 1))",
       "1:20: syntax error: definition after expression: (define x 1)");
  EVAL("(lambda () (define x 1))",
       "1:1: syntax error: body without expression: ((define x 1))");
  EVAL("(lambda () (define x 1) (define x 2) x)",
       "1:25: syntax error: duplicate definition: (define x 2)");
  EVAL("(1 . 2)", "1:1: syntax error: bad combination: (1 . 2)");
}

static void test_tail_calls(void) {
  scheme__vm_set_stack_limit(vm, 2000);
  EVAL("(define (loop n) (if (= n 0) 'done (loop (- n 1)))) (loop 100000)",
       "done");
  EVAL("(define (ev? n) (if (= n 0) #t (od? (- n 1))))"
       "(define (od? n) (if (= n 0) #f (ev? (- n 1))))"
       "(ev? 100001)",
       "#f");
  EVAL("(define (loop n) (if (= n 0) 'done (apply loop (list (- n 1)))))"
       "(loop 100000)",
       "done");
  EVAL("(define (loop n)"
       "  (begin 1 (if (> n 0) (begin (loop (- n 1))) n)))"
       "(loop 100000)",
       "0");
  EVAL("(define (loop n) (if (= n 0) 0"
       "  (call-with-values (lambda () (values n 1))"
       "    (lambda (a b) (loop (- a b))))))"
       "(loop 100000)",
       "0");
  EVAL("(define (loop n) (if (= n 0) 0"
       "  (call/cc (lambda (k) (loop (- n 1))))))"
       "(loop 100000)",
       "0");
  EVAL("(define (loop n) (if (= n 0) 0 (dynamic-wind"
       "  (lambda () #f) (lambda () n) (lambda () #f))))"
       "(loop 100000)",
       "100000");
  scheme__vm_set_stack_limit(vm, DEFAULT_STACK_LIMIT);
}

/* Programs whose loops become jumps, with and without optimization. */
static void test_loops(void) {
  for (int optimize = 1; optimize >= 0; optimize--) {
    scheme__compiler_optimizes = optimize;
    EVAL("(define (sum n) (let loop ((i 0) (acc 0))"
         " (if (< i n) (loop (+ i 1) (+ acc i)) acc)))"
         "(sum 100000)",
         "4999950000");
    EVAL("(+ 1 (let loop ((i 0)) (if (< i 5) (loop (+ i 1)) i)))", "6");
    EVAL("(let loop ((i 0) (fs '()))"
         " (if (< i 3) (loop (+ i 1) (cons (lambda () i) fs))"
         " (map (lambda (f) (f)) fs)))",
         "(2 1 0)");
    EVAL("(let loop ((i 0) (fs '()))"
         " (if (< i 3)"
         " (loop (+ i 1) (cons (lambda () (set! i (* i 10)) i) fs))"
         " (map (lambda (f) (f)) fs)))",
         "(20 10 0)");
    EVAL("(let f ((n 5)) (if (= n 0) 0 (+ n (f (- n 1)))))", "15");
    EVAL("(procedure? (let loop ((i 0)) (if (< i 3) (loop (+ i 1)) loop)))",
         "#t");
    EVAL("(let outer ((i 0) (acc '()))"
         " (if (< i 3)"
         " (let inner ((j 0) (acc acc))"
         " (if (< j i) (inner (+ j 1) (cons (list i j) acc))"
         " (outer (+ i 1) acc)))"
         " (reverse acc)))",
         "((1 0) (2 0) (2 1))");
    EVAL("(do ((i 0 (+ i 1)) (v (make-vector 3) v)) ((= i 3) v)"
         " (vector-set! v i (* i i)))",
         "#(0 1 4)");
    EVAL("(guard (e ((error-object? e) (error-object-message e)))"
         " (let loop ((i 0))"
         " (if (< i 2)"
         " (begin (let () (define a (if (= i 1) b 1)) (define b 2) a)"
         " (loop (+ i 1)))"
         " 'done)))",
         "\"variable used before its definition\"");
    EVAL("(guard (e ((error-object? e) (error-object-message e)))"
         " (let loop ((i 0)) (if (< i 1) (loop 1 2) i)))",
         "\"loop: expected 1 argument, got 2\"");
    EVAL("(define (f n) (define (g k) (if (= k 0) 'done (g (- k 1)))) (g n))"
         "(f 1000000)",
         "done");
    EVAL("(let ((k #f) (count 0))"
         " (let ((result (let loop ((i 0))"
         " (if (= i 2) (call/cc (lambda (c) (set! k c))))"
         " (if (< i 4) (loop (+ i 1)) i))))"
         " (set! count (+ count 1))"
         " (if (< count 3) (k #f))"
         " (list result count)))",
         "(4 3)");
  }
  scheme__compiler_optimizes = true;
}

static void test_fuel(void) {
  char expected[32];
  snprintf(expected, sizeof(expected), "status %d",
           (int)SCHEME_ERROR_STEP_LIMIT);
  scheme__vm_set_fuel(vm, 1000);
  EVAL("(let loop () (loop))", expected);
  EVAL("(define (f) (guard (e (#t (f))) (f))) (f)", expected);
  /* Even the closure of a top-level form takes fuel. */
  EVAL("(+ 1 2)", expected);
  scheme__vm_set_fuel(vm, 1000);
  EVAL("(let loop ((n 0)) (if (< n 500) (loop (+ n 1)) n))", "500");
  scheme__vm_set_fuel(vm, SIZE_MAX);
  EVAL("(let loop ((n 0)) (if (< n 5000) (loop (+ n 1)) n))", "5000");
}

static void test_deep_recursion(void) {
  EVAL("(define (count n) (if (= n 0) 0 (+ 1 (count (- n 1)))))"
       "(count 1000000)",
       "1000000");
  EVAL("(define (build n) (if (= n 0) '() (cons n (build (- n 1)))))"
       "(length (build 1000000))",
       "1000000");
  EVAL("(length (map (lambda (x) x) (make-list 1000000 0)))", "1000000");

  scheme__vm_set_stack_limit(vm, 100000);
  EVAL("(define (deep n) (+ 1 (deep n))) (deep 0)",
       "1:23: error: stack overflow");
  EVAL("(call/cc (lambda (k)"
       "  (with-exception-handler"
       "    (lambda (e) (k (error-object-message e)))"
       "    (lambda () (deep 0)))))",
       "\"stack overflow\"");
  /* The handler can recover more than once. */
  EVAL("(define (safe-deep)"
       "  (call/cc (lambda (k)"
       "    (with-exception-handler"
       "      (lambda (e) (k 'recovered))"
       "      (lambda () (deep 0))))))"
       "(list (safe-deep) (safe-deep))",
       "(recovered recovered)");
  /* Plain calls in between do not keep the reserve in use. */
  EVAL("(define (plain n) (if (= n 0) 0 (+ 1 (plain (- n 1)))))"
       "(define (catch-deep)"
       "  (call/cc (lambda (k)"
       "    (with-exception-handler (lambda (e) (k (plain 10)))"
       "      (lambda () (deep 0))))))"
       "(list (catch-deep) (plain 1000) (catch-deep) (catch-deep))",
       "(10 1000 10 10)");
  /* A handler that overflows the reserve, too, ends the evaluation. */
  EVAL("(with-exception-handler (lambda (e) (deep 0)) (lambda () (deep 0)))",
       "status 1");
  EVAL("(+ 1 2)", "3");
  scheme__vm_set_stack_limit(vm, DEFAULT_STACK_LIMIT);
}

static void test_continuations(void) {
  EVAL("(call/cc (lambda (k) (+ 1 (k 42))))", "42");
  EVAL("(+ 1 (call/cc (lambda (k) 1)))", "2");
  EVAL("(call-with-current-continuation procedure?)", "#t");
  EVAL("(define (find-first pred l)"
       "  (call/cc (lambda (return)"
       "    (for-each (lambda (x) (if (pred x) (return x) #f)) l)"
       "    #f)))"
       "(list (find-first even? '(1 3 4 5)) (find-first even? '(1 3)))",
       "(4 #f)");
  /* Reentry. */
  EVAL("(define (f)"
       "  (define k #f)"
       "  (define n 0)"
       "  (define r (call/cc (lambda (c) (set! k c) 0)))"
       "  (set! n (+ n 1))"
       "  (if (< r 3) (k (+ r 1)) (list r n)))"
       "(f)",
       "(3 4)");
  /* A generator that resumes its own continuation. */
  EVAL("(define (make-gen l)"
       "  (define return #f)"
       "  (define resume #f)"
       "  (lambda ()"
       "    (call/cc (lambda (r)"
       "      (set! return r)"
       "      (if resume"
       "          (resume #f)"
       "          (begin"
       "            (for-each (lambda (x)"
       "                        (call/cc (lambda (next)"
       "                          (set! resume next)"
       "                          (return x))))"
       "                      l)"
       "            (return 'end)))))))"
       "(define g (make-gen '(a b)))"
       "(define r1 (g)) (define r2 (g)) (define r3 (g))"
       "(list r1 r2 r3)",
       "(a b end)");
  /* Multiple values passed to a continuation. */
  EVAL("(call-with-values (lambda () (call/cc (lambda (k) (k 1 2)))) list)",
       "(1 2)");
  EVAL("(call/cc (lambda (k) (k)))", "");
  /* Escape from deep recursion. */
  EVAL("(define (dive n k) (if (= n 0) (k 'out) (+ 1 (dive (- n 1) k))))"
       "(call/cc (lambda (k) (dive 100000 k)))",
       "out");
}

static void test_dynamic_wind(void) {
  EVAL("(define trace '())"
       "(define (note x) (set! trace (cons x trace)))"
       "(dynamic-wind (lambda () (note 'before))"
       "              (lambda () (note 'during) 'result)"
       "              (lambda () (note 'after)))",
       "result");
  EVAL("(reverse trace)", "(before during after)");
  /* Escaping runs the after thunk. */
  EVAL("(set! trace '())"
       "(call/cc (lambda (k)"
       "  (dynamic-wind (lambda () (note 'in))"
       "                (lambda () (k 'escaped) (note 'never))"
       "                (lambda () (note 'out)))))",
       "escaped");
  EVAL("(reverse trace)", "(in out)");
  /* Reentry runs the before thunk again. */
  EVAL("(set! trace '())"
       "(define (f)"
       "  (define k #f)"
       "  (define n 0)"
       "  (dynamic-wind (lambda () (note 'in))"
       "                (lambda () (call/cc (lambda (c) (set! k c))))"
       "                (lambda () (note 'out)))"
       "  (set! n (+ n 1))"
       "  (if (< n 3) (k #f) n))"
       "(f)",
       "3");
  EVAL("(reverse trace)", "(in out in out in out)");
  /* Nested extents unwind innermost first and rewind outermost first. */
  EVAL("(set! trace '())"
       "(define saved #f)"
       "(define count 0)"
       "(dynamic-wind"
       "  (lambda () (note 'a-in))"
       "  (lambda ()"
       "    (dynamic-wind"
       "      (lambda () (note 'b-in))"
       "      (lambda () (call/cc (lambda (k) (set! saved k))))"
       "      (lambda () (note 'b-out))))"
       "  (lambda () (note 'a-out)))"
       "(set! count (+ count 1))"
       "(if (< count 2) (saved #f) #f)"
       "(reverse trace)",
       "(a-in b-in b-out a-out a-in b-in b-out a-out)");
  CHECK(scheme_is_empty_list(scheme__vm_get(vm, SCHEME__VM_WINDERS)));
  /* Jumping between sibling extents. */
  EVAL("(set! trace '())"
       "(define k2 #f)"
       "(define done #f)"
       "(dynamic-wind (lambda () (note 'x-in))"
       "  (lambda () (call/cc (lambda (k) (set! k2 k))))"
       "  (lambda () (note 'x-out)))"
       "(if done #f"
       "  (dynamic-wind (lambda () (note 'y-in))"
       "    (lambda () (set! done #t) (k2 #f))"
       "    (lambda () (note 'y-out))))"
       "(reverse trace)",
       "(x-in x-out y-in y-out x-in x-out)");
}

static void test_exceptions(void) {
  EVAL("(with-exception-handler"
       "  (lambda (e) (* e 2))"
       "  (lambda () (+ 1 (raise-continuable 20))))",
       "41");
  EVAL("(call/cc (lambda (k)"
       "  (with-exception-handler"
       "    (lambda (e) (k (list 'caught e)))"
       "    (lambda () (raise 'oops)))))",
       "(caught oops)");
  EVAL("(with-exception-handler (lambda (e) 0) (lambda () (raise 'oops)))",
       "error: handler returned from non-continuable exception oops");
  EVAL("(define (catch thunk)"
       "  (call/cc (lambda (k)"
       "    (with-exception-handler (lambda (e) (k e)) thunk))))"
       "(define e (catch (lambda () (error \"bad thing\" 1 2))))"
       "(list (error-object? e) (error-object-message e)"
       "      (error-object-irritants e))",
       "(#t \"bad thing\" (1 2))");
  EVAL("(define e (catch (lambda () (car 1))))"
       "(list (error-object? e) (error-object-message e)"
       "      (error-object-irritants e))",
       "(#t \"car: wrong type of argument\" (1))");
  EVAL("(error-object? (catch (lambda () (raise 1))))", "#f");
  EVAL("(read-error? (catch (lambda () (read (open-input-string \")\")))))",
       "#t");
  EVAL("(file-error? (catch (lambda ()"
       "  (open-input-file \"/nonexistent/file\"))))",
       "#t");
  EVAL("(file-error? (catch (lambda () (car 1))))", "#f");
  EVAL("(read-error? (catch (lambda () (car 1))))", "#f");
  /* Handlers run with the outer handlers installed. */
  EVAL("(catch (lambda ()"
       "  (with-exception-handler"
       "    (lambda (e) (raise (list 'outer e)))"
       "    (lambda () (raise 'inner)))))",
       "(outer inner)");
  EVAL("(with-exception-handler"
       "  (lambda (e) 'outer)"
       "  (lambda ()"
       "    (with-exception-handler"
       "      (lambda (e) (raise-continuable (list 'inner e)))"
       "      (lambda () (raise-continuable 'x)))))",
       "outer");
  /* The handlers are restored after escaping. */
  EVAL("(catch (lambda () (raise 1))) #t", "#t");
  CHECK(scheme_is_empty_list(scheme__vm_get(vm, SCHEME__VM_HANDLERS)));
  EVAL("(define seen '())"
       "(with-exception-handler"
       "  (lambda (e) (set! seen (cons e seen)) 'continued)"
       "  (lambda ()"
       "    (raise-continuable 1)"
       "    (raise-continuable 2)))"
       "seen",
       "(2 1)");
  EVAL("(with-exception-handler 5 (lambda () 1))",
       "error: with-exception-handler: handler is not a procedure 5");
  /* Errors in after thunks during an escape are raised normally. */
  EVAL("(catch (lambda ()"
       "  (dynamic-wind (lambda () #f)"
       "                (lambda () (raise 'first))"
       "                (lambda () #f))))",
       "first");
  /* An uncaught error leaves no extents or handlers behind. */
  EVAL("(dynamic-wind (lambda () #f) (lambda () (raise 'x))"
       "  (lambda () #f))",
       "raised: x");
  CHECK(scheme_is_empty_list(scheme__vm_get(vm, SCHEME__VM_WINDERS)));
  CHECK(scheme_is_empty_list(scheme__vm_get(vm, SCHEME__VM_HANDLERS)));
}

static void test_values(void) {
  EVAL("(values 1 2 3)", "1 2 3");
  EVAL("(values)", "");
  EVAL("(values 'one)", "one");
  EVAL("(call-with-values (lambda () (values 1 2)) +)", "3");
  EVAL("(call-with-values (lambda () (values)) list)", "()");
  EVAL("(call-with-values (lambda () 5) list)", "(5)");
  EVAL("(call-with-values (lambda () (floor/ 7 2)) list)", "(3 1)");
  EVAL("(call-with-values (lambda () (truncate/ -7 2)) list)", "(-3 -1)");
  EVAL("(call-with-values (lambda () (exact-integer-sqrt 17)) list)", "(4 1)");
  EVAL("(apply + 1 2 '(3 4))", "10");
  EVAL("(apply list '())", "()");
  EVAL("(apply + (make-list 100000 1))", "100000");
  EVAL("(apply car '(1))", "1:1: error: car: wrong type of argument 1");
  EVAL("(apply + 1 2)", "1:1: error: apply: wrong type of argument 2");
}

static void test_higher_order(void) {
  EVAL("(map + '(1 2 3) '(10 20 30))", "(11 22 33)");
  EVAL("(map + '(1 2 3) '(10 20))", "(11 22)");
  EVAL("(map car '((a) (b)))", "(a b)");
  EVAL("(define acc '())"
       "(for-each (lambda (x y) (set! acc (cons (+ x y) acc)))"
       "  '(1 2) '(3 4))"
       "acc",
       "(6 4)");
  EVAL("(vector-map (lambda (x) (* x x)) #(1 2 3))", "#(1 4 9)");
  EVAL("(define sum 0)"
       "(vector-for-each (lambda (x) (set! sum (+ sum x))) #(1 2 3))"
       "sum",
       "6");
  EVAL("(string-map char-upcase \"abc\")", "\"ABC\"");
  EVAL("(define n 0)"
       "(string-for-each (lambda (c d) (set! n (+ n 1))) \"abc\" \"de\")"
       "n",
       "2");
  EVAL("(member 2.0 '(1 2 3) =)", "(2 3)");
  EVAL("(member '(b) '(a (b) c))", "((b) c)");
  EVAL("(member 'z '(a b))", "#f");
  EVAL("(assoc 2.0 '((1 a) (2 b)) =)", "(2 b)");
  EVAL("(assoc \"b\" '((\"a\" . 1) (\"b\" . 2)))", "(\"b\" . 2)");
  EVAL("(procedure? car)", "#t");
  EVAL("(procedure? (lambda () 1))", "#t");
  EVAL("(procedure? 'car)", "#f");
  EVAL("car", "#<procedure car>");
  EVAL("(define (named) 1) named", "#<procedure named>");
  EVAL("(eval '(* 6 7))", "42");
  EVAL("(eval '(define evaluated 5) (interaction-environment)) evaluated", "5");
  EVAL("(eval '(if))", "1:1: error: bad conditional (if)");
}

static void test_lists(void) {
  EVAL("(cons 1 2)", "(1 . 2)");
  EVAL("(car '(1 2))", "1");
  EVAL("(cdr '(1 2))", "(2)");
  EVAL("(caddr '(1 2 3))", "3");
  EVAL("(cdddr '(1 2 3 4))", "(4)");
  EVAL("(cadadr '(1 (2 3)))", "3");
  EVAL("(cadr '(1))", "1:1: error: cadr: wrong type of argument (1)");
  EVAL("(define p (list 1 2)) (set-cdr! p 5) p", "(1 . 5)");
  EVAL("(list (null? '()) (null? '(1)) (pair? '()) (pair? '(1)))",
       "(#t #f #f #t)");
  EVAL("(list (list? '(1 2)) (list? '(1 . 2)) (list? '()))", "(#t #f #t)");
  EVAL("(define c (list 1 2)) (set-cdr! (cdr c) c) (list? c)", "#f");
  EVAL("(length c)",
       "1:1: error: length: wrong type of argument #0=(1 2 . #0#)");
  EVAL("(make-list 3 'x)", "(x x x)");
  EVAL("(length '(1 2 3))", "3");
  EVAL("(append '(1) '(2 3) '() '(4 . 5))", "(1 2 3 4 . 5)");
  EVAL("(append)", "()");
  EVAL("(append '() 'a)", "a");
  EVAL("(append '(1) 'a)", "(1 . a)");
  EVAL("(reverse '(1 2 3))", "(3 2 1)");
  EVAL("(list-tail '(1 2 3) 2)", "(3)");
  EVAL("(list-tail '(1 2) 3)",
       "1:1: error: list-tail: argument out of range 3");
  EVAL("(list-ref '(a b c) 1)", "b");
  EVAL("(define l (list 1 2 3)) (list-set! l 1 'x) l", "(1 x 3)");
  EVAL("(list-copy '(1 2 . 3))", "(1 2 . 3)");
  EVAL("(define a (list 1 2)) (eq? a (list-copy a))", "#f");
  EVAL("(memq 'c '(a b c d))", "(c d)");
  EVAL("(memv 101 '(100 101 102))", "(101 102)");
  EVAL("(assq 'b '((a 1) (b 2)))", "(b 2)");
  EVAL("(assv 5 '((2 3) (5 7)))", "(5 7)");
  EVAL("(memq 'x c)",
       "1:1: error: memq: wrong type of argument #0=(1 2 . #0#)");
}

static void test_equivalence(void) {
  EVAL("(list (eq? 'a 'a) (eq? '() '()) (eq? car car))", "(#t #t #t)");
  EVAL("(list (eqv? 1.5 1.5) (eqv? 100000000000000000000"
       " 100000000000000000000) (eqv? 1/2 1/2) (eqv? 1 1.0))",
       "(#t #t #t #f)");
  EVAL("(list (eqv? 0.0 -0.0) (eqv? +nan.0 +nan.0) (eqv? 1+2i 1+2i))",
       "(#f #t #t)");
  EVAL("(list (eqv? \"\" \"x\") (eqv? #\\a #\\a))", "(#f #t)");
  EVAL("(list (equal? '(1 (2 #(3))) (list 1 (list 2 (vector 3))))"
       " (equal? \"abc\" \"abc\") (equal? #u8(1 2) #u8(1 2))"
       " (equal? '(1 2) '(1 3)) (equal? #(1) #(1 2)))",
       "(#t #t #t #f #f)");
  EVAL("(define x (list 1 2)) (set-cdr! (cdr x) x)"
       "(define y (list 1 2 1 2)) (set-cdr! (cdddr y) y)"
       "(equal? x y)",
       "#t");
  EVAL("(define z (list 1 2 1 3)) (set-cdr! (cdddr z) z) (equal? x z)", "#f");
  EVAL("(list (not #f) (not 0) (boolean? #f) (boolean? '())"
       " (boolean=? #t #t #t) (boolean=? #t #f))",
       "(#t #f #t #f #t #f)");
  EVAL("(list (symbol? 'a) (symbol=? 'a 'a) (symbol->string 'abc)"
       " (string->symbol \"x y\"))",
       "(#t #t \"abc\" |x y|)");
}

static void test_numbers(void) {
  EVAL("(list (+) (+ 1 2 3) (*) (* 2 3 4) (- 5) (- 10 1 2) (/ 2) (/ 6 4))",
       "(0 6 1 24 -5 7 1/2 3/2)");
  EVAL("(list (= 1 1.0 1) (< 1 2 3) (< 1 3 2) (>= 3 3 2) (> 1 +nan.0))",
       "(#t #t #f #t #f)");
  EVAL("(list (max 1 2.0) (min 1 2) (abs -7/2))", "(2.0 1 7/2)");
  EVAL("(list (quotient 17 -5) (remainder 17 -5) (modulo 17 -5))", "(-3 2 -3)");
  EVAL("(list (gcd 12 18) (lcm 4 6) (gcd) (lcm))", "(6 12 0 1)");
  EVAL("(list (floor 2.5) (ceiling 2.5) (round 2.5) (truncate -2.5)"
       " (round 7/2))",
       "(2.0 3.0 2.0 -2.0 4)");
  EVAL("(list (exact 2.5) (inexact 1/4) (exact->inexact 1/2))",
       "(5/2 0.25 0.5)");
  EVAL("(list (number? 1) (complex? 1+i) (real? 1+i) (rational? 1.5)"
       " (integer? 2.0) (exact? 1/2) (inexact? 1.0) (exact-integer? 2.0))",
       "(#t #t #f #t #t #t #t #f)");
  EVAL("(list (nan? +nan.0) (infinite? -inf.0) (finite? 1) (zero? 0.0)"
       " (positive? 1) (negative? -1) (odd? 3) (even? 3))",
       "(#t #t #t #t #t #t #t #f)");
  EVAL("(list (numerator 6/4) (denominator 6/4) (square 1/2)"
       " (sqrt 16) (sqrt -4) (expt 2 100))",
       "(3 2 1/4 4 0+2i 1267650600228229401496703205376)");
  EVAL("(list (exp 0) (log 1) (sin 0) (atan 1 1) (log 100 10))",
       "(1 0 0 0.7853981633974483 2.0)");
  EVAL("(list (make-rectangular 1 2) (real-part 1+2i) (imag-part 1+2i)"
       " (magnitude -5) (angle 1))",
       "(1+2i 1 2 5 0)");
  EVAL("(list (number->string 255 16) (number->string 1.5)"
       " (string->number \"#xff\") (string->number \"1e2\")"
       " (string->number \"abc\") (string->number \"101\" 2))",
       "(\"ff\" \"1.5\" 255 100.0 #f 5)");
  EVAL("(rationalize 1/3 1/100)", "1/3");
  EVAL("(+ 'a 1)", "1:1: error: +: wrong type of argument a");
  EVAL("(- 1 'a)", "1:1: error: -: wrong type of argument a");
  EVAL("(< 1 'a)", "1:1: error: <: wrong type of argument a");
  EVAL("(max 'a 1)", "1:1: error: max: wrong type of argument a");
  EVAL("(odd? 1.5)", "1:1: error: odd?: wrong type of argument 1.5");
  EVAL("(number->string 10 3)",
       "1:1: error: number->string: argument out of range 3");
}

static void test_text(void) {
  EVAL("(list (char? #\\a) (char->integer #\\A) (integer->char 955))",
       "(#t 65 #\\λ)");
  EVAL("(integer->char 55296)",
       "1:1: error: integer->char: argument out of range 55296");
  EVAL("(list (char<? #\\a #\\b #\\c) (char=? #\\a #\\A)"
       " (char-ci=? #\\a #\\A) (char-ci<? #\\a #\\B))",
       "(#t #f #t #t)");
  EVAL("(list (char-alphabetic? #\\ä) (char-numeric? #\\5)"
       " (char-whitespace? #\\tab) (char-upper-case? #\\Ä)"
       " (char-lower-case? #\\a) (digit-value #\\7) (digit-value #\\a))",
       "(#t #t #t #t #t 7 #f)");
  EVAL("(list (char-upcase #\\ä) (char-downcase #\\Σ)"
       " (char-foldcase #\\Σ))",
       "(#\\Ä #\\σ #\\σ)");
  EVAL("(list (make-string 3 #\\x) (string #\\a #\\b) (string-length"
       " \"äöü\") (string-ref \"abc\" 1))",
       "(\"xxx\" \"ab\" 3 #\\b)");
  EVAL("(define s (make-string 2 #\\a)) (string-set! s 1 #\\λ) s", "\"aλ\"");
  EVAL("(string-ref \"\" 0)",
       "1:1: error: string-ref: argument out of range 0");
  EVAL("(list (string=? \"a\" \"a\" \"a\") (string<? \"a\" \"b\")"
       " (string<? \"ab\" \"a\") (string>? \"b\" \"a\")"
       " (string<=? \"a\" \"a\") (string<? \"z\" \"ä\"))",
       "(#t #t #f #t #t #t)");
  EVAL("(list (string-ci=? \"Straße\" \"STRASSE\")"
       " (string-ci<? \"a\" \"B\"))",
       "(#t #t)");
  EVAL("(list (string-upcase \"straße\") (string-downcase \"ÄB\")"
       " (string-foldcase \"ΣA\"))",
       "(\"STRASSE\" \"äb\" \"σa\")");
  EVAL("(list (substring \"hello\" 1 3) (string-append \"a\" \"bc\" \"\")"
       " (string-copy \"hello\" 2) (string->list \"abc\" 1)"
       " (list->string '(#\\x #\\y)))",
       "(\"el\" \"abc\" \"llo\" (#\\b #\\c) \"xy\")");
  EVAL("(define s (string-copy \"abcde\")) (string-copy! s 1 \"xyz\" 1) s",
       "\"ayzde\"");
  EVAL("(define s (string-copy \"abcde\")) (string-copy! s 1 s 0 3) s",
       "\"aabce\"");
  EVAL("(define s (string-copy \"abcde\")) (string-fill! s #\\z 3) s",
       "\"abczz\"");
  EVAL("(string-copy! (make-string 2) 1 \"abc\")",
       "1:1: error: string-copy!: argument out of range 1");
  EVAL("(list (string->utf8 \"λ\") (utf8->string #u8(206 187 97) 2))",
       "(#u8(206 187) \"a\")");
  EVAL("(utf8->string #u8(255))",
       "1:1: error: utf8->string: invalid UTF-8 #u8(255)");
  EVAL("(substring \"abc\" 2 1)",
       "1:1: error: substring: argument out of range 2");
}

static void test_vectors(void) {
  EVAL("(list (vector? #(1)) (make-vector 2 'a) (vector 1 2)"
       " (vector-length #(1 2 3)) (vector-ref #(1 2 3) 2))",
       "(#t #(a a) #(1 2) 3 3)");
  EVAL("(define v (make-vector 3 0)) (vector-set! v 0 'x) v", "#(x 0 0)");
  EVAL("(list (vector->list #(1 2 3) 1) (list->vector '(1 2))"
       " (vector->string #(#\\a #\\b)) (string->vector \"abc\" 1 2))",
       "((2 3) #(1 2) \"ab\" #(#\\b))");
  EVAL("(list (vector-copy #(1 2 3) 1) (vector-append #(1) #() #(2 3)))",
       "(#(2 3) #(1 2 3))");
  EVAL("(define v (vector 1 2 3 4 5)) (vector-copy! v 0 v 2) v",
       "#(3 4 5 4 5)");
  EVAL("(define v (vector 1 2 3)) (vector-fill! v 'z 1 2) v", "#(1 z 3)");
  EVAL("(vector-ref #() 0)", "1:1: error: vector-ref: argument out of range 0");
  EVAL("(vector-ref #(1) 'a)",
       "1:1: error: vector-ref: wrong type of argument a");
  EVAL("(string-ref \"\" 'a)",
       "1:1: error: string-ref: wrong type of argument a");
  EVAL("(vector->string #(1))",
       "1:1: error: vector->string: wrong type of argument #(1)");
  EVAL("(list (bytevector? #u8()) (make-bytevector 2 7) (bytevector 1 2)"
       " (bytevector-length #u8(1 2 3)) (bytevector-u8-ref #u8(9 8) 1))",
       "(#t #u8(7 7) #u8(1 2) 3 8)");
  EVAL("(define b (bytevector 1 2 3)) (bytevector-u8-set! b 0 255) b",
       "#u8(255 2 3)");
  EVAL("(bytevector 256)", "1:1: error: bytevector: argument out of range 256");
  EVAL("(list (bytevector-copy #u8(1 2 3) 1)"
       " (bytevector-append #u8(1) #u8(2 3)))",
       "(#u8(2 3) #u8(1 2 3))");
  EVAL("(define b (bytevector 1 2 3 4)) (bytevector-copy! b 1 #u8(9 9))"
       " b",
       "#u8(1 9 9 4)");
}

static void test_ports(void) {
  EVAL("((lambda (p) (write '(1 \"a\") p) (display \"a\" p)"
       "  (write-char #\\b p) (write-string \"cde\" p 1) (newline p)"
       "  (get-output-string p))"
       " (open-output-string))",
       "\"(1 \\\"a\\\")abde\\n\"");
  EVAL("(define p (open-input-string \"(a . b) 42 \\\"s\\\"\"))"
       "(list (read p) (read p) (read p) (eof-object? (read p)))",
       "((a . b) 42 \"s\" #t)");
  EVAL("(define p (open-input-string \"ab\\ncd\"))"
       "(list (peek-char p) (read-char p) (read-line p) (read-string 5 p)"
       " (eof-object? (read-char p)) (char-ready? p))",
       "(#\\a #\\a \"b\" \"cd\" #t #t)");
  EVAL("(define p (open-input-bytevector #u8(1 2 3 4)))"
       "(list (peek-u8 p) (read-u8 p) (read-bytevector 2 p) (u8-ready? p)"
       " (read-u8 p) (eof-object? (read-u8 p)))",
       "(1 1 #u8(2 3) #t 4 #t)");
  EVAL("(define b (make-bytevector 4 0))"
       "(define p (open-input-bytevector #u8(7 8)))"
       "(list (read-bytevector! b p 1) b)",
       "(2 #u8(0 7 8 0))");
  EVAL("((lambda (p) (write-u8 1 p) (write-bytevector #u8(2 3 4) p 1 2)"
       "  (get-output-bytevector p))"
       " (open-output-bytevector))",
       "#u8(1 3)");
  EVAL("(define p (open-input-string \"\"))"
       "(list (port? p) (input-port? p) (output-port? p) (textual-port? p)"
       " (binary-port? p) (input-port-open? p))",
       "(#t #t #f #t #f #t)");
  EVAL("(close-port p) (input-port-open? p)", "#f");
  EVAL("(read-char p)", "1:1: error: read-char: port is closed #<port>");
  EVAL("(read-char (open-output-string))",
       "1:1: error: read-char: wrong type of argument #<port>");
  EVAL("(read (open-input-string \"(1 .)\"))",
       "1:1: error: read: 1:5: unexpected ) #<port>");
  EVAL("(list (eof-object) (eof-object? (eof-object)))", "(#<eof> #t)");
  EVAL("(output-port? (current-output-port))", "#t");
  EVAL("(open-input-file \"/nonexistent/file\")",
       "1:1: error: open-input-file: cannot open file "
       "\"/nonexistent/file\"");
  EVAL("(define name \"test_vm_file.txt\")"
       "(call-with-output-file name (lambda (p) (write '(data 1) p)))"
       "(list (file-exists? name) (call-with-input-file name read))",
       "(#t (data 1))");
  EVAL("(with-output-to-file name (lambda () (display \"redirected\")))"
       "(with-input-from-file name read-line)",
       "\"redirected\"");
  EVAL("(delete-file name) (file-exists? name)", "#f");
  EVAL("(delete-file name)",
       "1:1: error: delete-file: cannot delete file \"test_vm_file.txt\"");
}

static void test_current_output(void) {
  EVAL("(display \"out\") (write 'put) (newline)", "");
  CHECK_EQ_INT(scheme_flush_output_port(gc, ports[0]), SCHEME_OK);
  const scheme__port *p = scheme__port_of(ports[0]);
  CHECK_EQ_BYTES(p->buffer, p->len, "output\n");
}

/* Text of n nested applications around a constant. */
static char *nested(const char *open, const char *middle, const char *close,
                    size_t n) {
  size_t lo = strlen(open), lm = strlen(middle), lc = strlen(close);
  char *text = malloc(n * (lo + lc) + lm + 1);
  CHECK(text != NULL);
  char *t = text;
  for (size_t k = 0; k < n; k++, t += lo)
    memcpy(t, open, lo);
  memcpy(t, middle, lm);
  t += lm;
  for (size_t k = 0; k < n; k++, t += lc)
    memcpy(t, close, lc);
  *t = '\0';
  return text;
}

static void check_nested(int line, const char *open, const char *middle,
                         const char *close, size_t n, const char *expected) {
  char *text = nested(open, middle, close, n);
  check_eval(line, text, expected);
  free(text);
}

#define NESTED(open, middle, close, n, expected)                               \
  check_nested(__LINE__, open, middle, close, n, expected)

static void test_deep_nesting(void) {
  NESTED("(+ 1 ", "0", ")", 100000, "100000");
  NESTED("(if #t ", "'deep", " #f)", 100000, "deep");
  NESTED("((lambda (x) ", "x", ") 1)", 10000, "1");
  NESTED("(begin 1 ", "2", ")", 100000, "2");
  /* A deeply nested literal and procedures that walk it. */
  char *text = nested("(", "", ")", 1000000);
  size_t len = strlen(text);
  char *program = malloc(len + 100);
  CHECK(program != NULL);
  snprintf(program, len + 100, "(define d '%s) (equal? d (list-copy d))", text);
  check_eval(__LINE__, program, "#t");
  free(program);
  free(text);
}

static void test_derived_forms(void) {
  EVAL("(let ((x 1) (y 2)) (+ x y))", "3");
  EVAL("(let () 5)", "5");
  EVAL("(let ((x 1)) (define y 2) (+ x y))", "3");
  EVAL("(let loop ((i 0) (acc '())) (if (= i 3) acc"
       " (loop (+ i 1) (cons i acc))))",
       "(2 1 0)");
  EVAL("(let* ((x 1) (y (+ x 1))) (list x y))", "(1 2)");
  EVAL("(let* () 7)", "7");
  EVAL("(letrec ((ev? (lambda (n) (if (= n 0) #t (od? (- n 1)))))"
       " (od? (lambda (n) (if (= n 0) #f (ev? (- n 1))))))"
       " (ev? 100))",
       "#t");
  EVAL("(letrec* ((a 1) (b (+ a 1))) (list a b))", "(1 2)");
  EVAL("(cond ((assv 2 '((1 . a) (2 . b))) => cdr) (else 'no))", "b");
  EVAL("(cond (#f 1) ((+ 1 1)) (else 3))", "2");
  EVAL("(cond (#f 1) (else 2 3))", "3");
  EVAL("(cond (#f 1))", "");
  EVAL("(let ((else #f)) (cond (else 1)))", "");
  EVAL("(case (* 2 3) ((2 3 5 7) 'prime) ((1 4 6 8 9) 'composite))",
       "composite");
  EVAL("(case 'x ((a) 1) (else 2))", "2");
  EVAL("(case 9 ((1) 'a) (else => (lambda (x) (* x 2))))", "18");
  EVAL("(case 1 ((1) => (lambda (x) (+ x 1))))", "2");
  EVAL("(case 5 ((1) 'a))", "");
  EVAL("(and 1 2 3)", "3");
  EVAL("(and 1 #f 3)", "#f");
  EVAL("(and)", "#t");
  EVAL("(or #f 5)", "5");
  EVAL("(or #f #f)", "#f");
  EVAL("(or)", "#f");
  EVAL("(let ((temp 1)) (or #f temp))", "1");
  EVAL("(when (> 1 0) 'a 'b)", "b");
  EVAL("(when #f 'a)", "");
  EVAL("(unless #f 'a 'b)", "b");
  EVAL("(unless #t 'a)", "");
  EVAL("(do ((i 0 (+ i 1)) (s 0 (+ s i))) ((= i 5) s))", "10");
  EVAL("(do ((vec (make-vector 5)) (i 0 (+ i 1))) ((= i 5) vec)"
       " (vector-set! vec i i))",
       "#(0 1 2 3 4)");
  EVAL("(do ((i 0 (+ i 1))) ((= i 3)))", "");
  EVAL("(define (count n) (do ((i 0 (+ i 1))) ((= i n) i))) (count 100000)",
       "100000");
  EVAL("(let ((if list)) (when #t 1))", "1");
  EVAL("(let ((memv #f)) (case 1 ((1) 'one)))", "one");
}

static void test_derived_errors(void) {
  EVAL("(let ((x)) x)", "1:8: syntax error: bad let: (x)");
  EVAL("(let x)", "1:1: syntax error: bad let: (let x)");
  EVAL("(let* x 1)", "1:1: syntax error: bad let*: (let* x 1)");
  EVAL("(letrec ((1 2)) 3)", "1:11: syntax error: bad letrec: (1 2)");
  EVAL("(letrec ((a 1) (a 2)) a)",
       "1:1: syntax error: duplicate definition: (define a 2)");
  EVAL("(cond)", "1:1: syntax error: bad cond: (cond)");
  EVAL("(cond (else 1) (#t 2))",
       "1:1: syntax error: bad cond clause: (else 1)");
  EVAL("(cond ())", "1:1: syntax error: bad cond clause: ()");
  EVAL("(case)", "1:1: syntax error: bad case: (case)");
  EVAL("(case 1 (1 2))", "1:1: syntax error: bad case clause: (1 2)");
  EVAL("(when)", "1:1: syntax error: bad conditional: (when)");
  EVAL("(do ((i 0 1 2)) (#t))", "1:1: syntax error: bad do: (i 0 1 2)");
  EVAL("(do () ())", "1:1: syntax error: bad do: (do () ())");
  EVAL("(define (f) (g)\n  (let ((x 1 2)) x))",
       "2:10: syntax error: bad let: (x 1 2)");
  EVAL("let", "syntax error: keyword used as an expression: let");
  EVAL("(define cond 1)",
       "1:1: syntax error: cannot define a keyword: (define cond 1)");
}

static void test_quasiquote(void) {
  EVAL("`(1 ,(+ 1 1) ,@(list 3 4))", "(1 2 3 4)");
  EVAL("`(1 ,@'() 2)", "(1 2)");
  EVAL("`(1 . ,(+ 1 1))", "(1 . 2)");
  EVAL("`#(1 ,(+ 1 1) ,@(list 3))", "#(1 2 3)");
  EVAL("`#(a b)", "#(a b)");
  EVAL("`x", "x");
  EVAL("`()", "()");
  EVAL("(let ((name 'a)) `(list ,name ',name))", "(list a (quote a))");
  EVAL("`(a `(b ,(c ,(+ 1 2))))", "(a (quasiquote (b (unquote (c 3)))))");
  EVAL("`(a `(b ,,(+ 1 2)))", "(a (quasiquote (b (unquote 3))))");
  EVAL("`(a `(b ,@(c ,@(list 1 2))))",
       "(a (quasiquote (b (unquote-splicing (c 1 2)))))");
  EVAL("(let ((x '(1 2))) `(,@x . 3))", "(1 2 . 3)");
  EVAL("(let ((unquote list)) `(1 ,2))", "(1 (unquote 2))");
  EVAL("(define (f) `(1 ,(car '(2)))) (eq? (f) (f))", "#f");
  EVAL("(define (g) `(1 2)) (eq? (g) (g))", "#t");
  EVAL("(define saved cons) (define (cons a b) 'mine)"
       "(define r `(1 ,(+ 1 1))) (set! cons saved) r",
       "(1 2)");
  EVAL("(quasiquote 1 2)",
       "1:1: syntax error: bad quasiquotation: (quasiquote 1 2)");
}

static void test_macros(void) {
  EVAL("(define-syntax swap! (syntax-rules () ((_ a b)"
       " (let ((tmp a)) (set! a b) (set! b tmp)))))"
       "(define tmp 1) (define other 2) (swap! tmp other)"
       "(list tmp other)",
       "(2 1)");
  EVAL("(define-syntax my-or (syntax-rules () ((_) #f) ((_ e) e)"
       " ((_ e r ...) (let ((t e)) (if t t (my-or r ...))))))"
       "(let ((t 5)) (my-or #f t))",
       "5");
  EVAL("(define-syntax my-list (syntax-rules () ((_ a ...) (list a ...))))"
       "(let ((list vector)) (my-list 1 2))",
       "(1 2)");
  EVAL("(define-syntax ten (syntax-rules () ((_) 10)))"
       "(let ((ten (lambda () 5))) (ten))",
       "5");
  EVAL("(define (f) (define-syntax two (syntax-rules () ((_) 2)))"
       " (define x (two)) (+ x (two))) (f)",
       "4");
  EVAL("(define y 1) (define (g y) (define-syntax get-y"
       " (syntax-rules () ((_) y))) (get-y)) (g 7)",
       "7");
  EVAL("(let ((x 'outer)) (let-syntax ((m (syntax-rules () ((_) x))))"
       " (let ((x 'inner)) (m))))",
       "outer");
  EVAL("(let-syntax ((foo (syntax-rules () ((_ x) (* x 10))))) (foo 4))", "40");
  EVAL("(let ((x 1)) (let-syntax ((x (syntax-rules () ((_) 2))))"
       " (let-syntax ((y (syntax-rules () ((_) (x))))) (y))))",
       "2");
  EVAL("(letrec-syntax ((ev? (syntax-rules () ((_) #t) ((_ x . r)"
       " (od? . r)))) (od? (syntax-rules () ((_) #f) ((_ x . r)"
       " (ev? . r))))) (list (ev? 1 2) (od? 1 2 3)))",
       "(#t #t)");
  EVAL("(define-syntax while (syntax-rules () ((_ c body ...)"
       " (let lp () (when c body ... (lp))))))"
       "(define i 0) (while (< i 5) (set! i (+ i 1))) i",
       "5");
  EVAL("(define-syntax def-getter (syntax-rules () ((_ name value)"
       " (define (name) value)))) (def-getter get-five 5) (get-five)",
       "5");
  EVAL("(define-syntax def-macro (syntax-rules () ((_ name value)"
       " (define-syntax name (syntax-rules () ((_) value))))))"
       "(def-macro six 6) (six)",
       "6");
  EVAL("(define-syntax my-let* (syntax-rules () ((_ () body ...)"
       " (let () body ...)) ((_ ((x v) rest ...) body ...)"
       " (let ((x v)) (my-let* (rest ...) body ...)))))"
       "(my-let* ((a 1) (b (+ a 1))) (list a b))",
       "(1 2)");
  EVAL("(define-syntax m (syntax-rules () ((_) 'm))) (m)", "m");
  EVAL("(define-syntax q (syntax-rules () ((_ x) 'x))) (q (a #(b) \"c\"))",
       "(a #(b) \"c\")");
  EVAL("(define-syntax gen (syntax-rules () ((_) (let ((v 1)) v))))"
       "(let ((v 2)) (+ (gen) v))",
       "3");
  EVAL("(define-syntax m (syntax-rules () ((_) 1))) (define m 5) m", "5");
  EVAL("(define-syntax m (syntax-rules () ((_) 1))) m",
       "syntax error: keyword used as an expression: m");
  EVAL("(define-syntax m (syntax-rules () ((_) 1))) (list m)",
       "1:51: syntax error: keyword used as an expression: m");
  EVAL("(begin (define-syntax seven (syntax-rules () ((_) 7))) (seven))", "7");
  EVAL("(eval '(let ((x 1)) (cond (x => list))))", "(1)");
}

static void test_ellipsis(void) {
  EVAL("(define-syntax flat (syntax-rules () ((_ (a ...) ...)"
       " '(a ... ...)))) (flat (1 2) (3) () (4 5))",
       "(1 2 3 4 5)");
  EVAL("(define-syntax pairs (syntax-rules () ((_ (a b ...) ...)"
       " '((a . (b ...)) ...)))) (pairs (1 2 3) (4))",
       "((1 2 3) (4))");
  EVAL("(define-syntax tail (syntax-rules () ((_ a ... b c)"
       " '(b c (a ...))))) (tail 1 2 3 4)",
       "(3 4 (1 2))");
  EVAL("(tail 1 2)", "(1 2 ())");
  EVAL("(define-syntax dot (syntax-rules () ((_ a ... . r) '((a ...) r))))"
       "(list (dot 1 2 . 3) (dot 1 2))",
       "(((1 2) 3) ((1 2) ()))");
  EVAL("(define-syntax vec (syntax-rules () ((_ #(a ... b)) '(b a ...))))"
       "(vec #(1 2 3))",
       "(3 1 2)");
  EVAL("(define-syntax tovec (syntax-rules () ((_ a ...) #(a ... 0))))"
       "(tovec 1 2)",
       "#(1 2 0)");
  EVAL("(define-syntax esc (syntax-rules () ((_ a) '(a (... ...)))))"
       "(esc 1)",
       "(1 ...)");
  EVAL("(define-syntax esc2 (syntax-rules () ((_ a) '(... (a ...)))))"
       "(esc2 1)",
       "(1 ...)");
  EVAL("(define-syntax be-like-begin (syntax-rules () ((_ name)"
       " (define-syntax name (syntax-rules () ((_ e (... ...))"
       " (begin e (... ...))))))))"
       "(be-like-begin seq) (seq 1 2 3)",
       "3");
  EVAL("(define-syntax my-elli (syntax-rules ::: () ((_ a :::)"
       " '(a ::: ...)))) (my-elli 1 2)",
       "(1 2 ...)");
  EVAL("(define-syntax lit (syntax-rules (...) ((_ ...) 'dots)"
       " ((_ x) 'other))) (list (lit ...) (lit 1))",
       "(dots other)");
  EVAL("(define-syntax ign (syntax-rules () ((_ _ _ x) 'x))) (ign 1 2 3)", "3");
  EVAL("(define-syntax my-if (syntax-rules (then else)"
       " ((_ c then t else e) (if c t e)))) (my-if #f then 1 else 2)",
       "2");
  EVAL("(let ((then 0)) (my-if #f then 1 else 2))",
       "1:17: syntax error: no syntax rule matches:"
       " (my-if #f then 1 else 2)");
  EVAL("(define-syntax kw (syntax-rules () ((_ 1 \"s\" #\\c) 'yes)"
       " ((_ . x) 'no))) (list (kw 1 \"s\" #\\c) (kw 1 \"t\" #\\c))",
       "(yes no)");
  EVAL("(define-syntax cross (syntax-rules () ((_ (a ...) (b ...))"
       " '((a b ...) ...)))) (cross (1 2) (x y))",
       "((1 x y) (2 x y))");
}

static void test_macro_errors(void) {
  EVAL("(define-syntax m (syntax-rules () ((_ a) a)))\n(m)",
       "2:1: syntax error: no syntax rule matches: (m)");
  EVAL("(define-syntax m (syntax-rules () ((_ a ...) (a))))\n(m 1)",
       "2:1: syntax error: pattern variable needs an ellipsis: a");
  EVAL("(define-syntax m (syntax-rules () ((_ a) (a ...))))\n(m 1)",
       "2:1: syntax error: no pattern variable before ellipsis: a");
  EVAL("(define-syntax m (syntax-rules () ((_ (a ...) (b ...))"
       " '((a b) ...))))\n(m (1 2) (3))",
       "2:1: syntax error: sequences of different length: (a b)");
  EVAL("(define-syntax m (syntax-rules () ((_ ... a) a)))",
       "1:1: syntax error: misplaced ellipsis: (... a)");
  EVAL("(define-syntax m (syntax-rules () ((_ a ... b ...) a)))",
       "1:1: syntax error: misplaced ellipsis: (a ... b ...)");
  EVAL("(define-syntax m (syntax-rules (1) ((_) 1)))",
       "1:1: syntax error: literal is not an identifier:"
       " (syntax-rules (1) ((_) 1))");
  EVAL("(define-syntax m (syntax-rules () (_ 1)))",
       "1:1: syntax error: bad syntax rule: (_ 1)");
  EVAL("(define-syntax m (syntax-rules ()))\n(m)",
       "2:1: syntax error: no syntax rule matches: (m)");
  EVAL("(define-syntax m 5)", "1:1: syntax error: bad macro transformer: 5");
  EVAL("(define-syntax m)",
       "1:1: syntax error: bad syntax definition: (define-syntax m)");
  EVAL("(define-syntax if (syntax-rules () ((_) 1)))",
       "1:1: syntax error: cannot define a keyword:"
       " (define-syntax if (syntax-rules () ((_) 1)))");
  EVAL("(syntax-rules () ((_) 1))",
       "1:1: syntax error: syntax-rules outside of a macro definition:"
       " (syntax-rules () ((_) 1))");
  EVAL("(define-syntax m (syntax-rules () ((_) (lambda (1) 1))))\n(m)",
       "2:1: syntax error: parameter is not an identifier:"
       " (lambda (1) 1)");
  EVAL("(define-syntax m (syntax-rules () ((_ x) (syntax-error"
       " \"expected an identifier\" x))))\n(m 5)",
       "2:1: syntax error: expected an identifier: (5)");
  EVAL("(syntax-error \"just this\")",
       "1:1: syntax error: just this: (syntax-error \"just this\")");
  EVAL("(syntax-error 5)",
       "1:1: syntax error: bad syntax-error: (syntax-error 5)");
  EVAL("(define (f) 1 (define-syntax m (syntax-rules () ((_) 1))) 2)",
       "1:15: syntax error: definition after expression:"
       " (define-syntax m (syntax-rules () ((_) 1)))");
  EVAL("(define-syntax def (syntax-rules () ((_ x) (define x 1))))"
       "(define (f) 1 (def y) y)",
       "1:73: syntax error: definition after expression: (define y 1)");
  EVAL("(let () (define-syntax m (syntax-rules () ((_) 1))) (define m 2)"
       " m)",
       "1:53: syntax error: duplicate definition: (define m 2)");
  EVAL("(let-syntax ((m 5)) 1)", "1:1: syntax error: bad macro transformer: 5");
  EVAL("(let-syntax (m) 1)", "1:1: syntax error: bad syntax binding: m");
  EVAL("(guard (e (#t (error-object-message e)))"
       " (eval '(let ((x)) x)))",
       "\"bad let\"");
}

static void test_deep_expansion(void) {
  /* A long list through an ellipsis and a deep recursive expansion. */
  size_t n = 100000;
  char *text = malloc(n * 2 + 128);
  CHECK(text != NULL);
  strcpy(text, "(define-syntax count (syntax-rules () ((_ a ...)"
               " (length '(a ...))))) (count");
  char *t = text + strlen(text);
  for (size_t k = 0; k < n; k++) {
    *t++ = ' ';
    *t++ = 'x';
  }
  strcpy(t, ")");
  EVAL(text, "100000");
  free(text);

  char *deep = nested("(m ", "1", ")", 20000);
  char *program = malloc(strlen(deep) + 128);
  CHECK(program != NULL);
  sprintf(program,
          "(define-syntax m (syntax-rules () ((_ x) (+ x 1))))"
          " %s",
          deep);
  EVAL(program, "20001");
  free(program);
  free(deep);

  EVAL("(define-syntax down (syntax-rules () ((_) 0) ((_ x . r)"
       " (+ 1 (down . r))))) (down a b c d e f g h i j)",
       "10");
  char *quoted = nested("(", "x", ")", 100000);
  char *qtext = malloc(strlen(quoted) + 128);
  CHECK(qtext != NULL);
  sprintf(qtext,
          "(define-syntax q (syntax-rules () ((_ x) 'x)))"
          " (pair? (q %s))",
          quoted);
  EVAL(qtext, "#t");
  free(qtext);
  free(quoted);
}

static void test_standard_macros(void) {
  EVAL("(let-values (((a b) (values 1 2)) ((c . d) (values 3 4 5)))"
       " (list a b c d))",
       "(1 2 3 (4 5))");
  EVAL("(let-values ((all (values 1 2))) all)", "(1 2)");
  EVAL("(let ((a 'outer)) (let-values (((a) (values 1)) ((b) (values a)))"
       " (list a b)))",
       "(1 outer)");
  EVAL("(let*-values (((a) (values 1)) ((b) (values (+ a 1)))) (list a b))",
       "(1 2)");
  EVAL("(define-values (p q . r) (values 1 2 3 4)) (list p q r)",
       "(1 2 (3 4))");
  EVAL("(define-values (u v w) (values 1 2 3)) (list u v w)", "(1 2 3)");
  EVAL("(define-values all (values 1 2)) all", "(1 2)");
  EVAL("(define (f) (define-values (a b) (values 1 2)) (+ a b)) (f)", "3");
  EVAL("(define plus (case-lambda ((x) x) ((x y) (+ x y))"
       " ((x . rest) (apply + x rest))))"
       "(list (plus 1) (plus 1 2) (plus 1 2 3))",
       "(1 3 6)");
  EVAL("((case-lambda ((x) x)))", "error: case-lambda: no clause takes 0");
  EVAL("(define saved call-with-values)"
       "(define (call-with-values producer consumer) 'mine)"
       "(define r (let-values (((a b) (values 1 2))) (list a b)))"
       "(set! call-with-values saved) r",
       "(1 2)");
  EVAL("(define-syntax my-begin (syntax-rules () ((_ e ...)"
       " ((lambda () e ...))))) (my-begin 1 2)",
       "2");
}

static void test_guard(void) {
  EVAL("(guard (e (#t (list 'caught e))) (raise 'boom))", "(caught boom)");
  EVAL("(guard (e ((string? e) 'str) ((symbol? e) => list))"
       " (raise 'oops))",
       "(#t)");
  EVAL("(guard (e ((error-object? e) (error-object-message e)))"
       " (error \"bad thing\" 1))",
       "\"bad thing\"");
  EVAL("(guard (e (else 'other)) (car 1))", "other");
  EVAL("(guard (e ((string? e) 'no)) (raise 42))", "raised: 42");
  EVAL("(with-exception-handler (lambda (e) 10) (lambda ()"
       " (guard (e ((string? e) 'no)) (+ 1 (raise-continuable 5)))))",
       "11");
  EVAL("(guard (e (#t 'x)) 1 2)", "2");
  EVAL("(guard (e (#t 'x)) (values 1 2))", "1 2");
  EVAL("(guard (e ((assq 'a e) => cdr) ((assq 'b e)))"
       " (raise (list (cons 'a 42))))",
       "42");
  EVAL("(guard (e ((assq 'a e) => cdr) ((assq 'b e)))"
       " (raise (list (cons 'b 23))))",
       "(b . 23)");
  EVAL("(define trail '()) (guard (e (#t (set! trail (cons 'handled"
       " trail)))) (dynamic-wind (lambda () (set! trail (cons 'in trail)))"
       " (lambda () (raise 'x)) (lambda () (set! trail (cons 'out"
       " trail))))) trail",
       "(handled out in)");
  EVAL("(define (loop n) (if (= n 0) 'done (guard (e (#t (loop (- n 1))))"
       " (raise n)))) (loop 1000)",
       "done");
}

static void test_parameters(void) {
  EVAL("(define p (make-parameter 10 (lambda (x) (* x 2)))) (p)", "20");
  EVAL("(parameterize ((p 3)) (p))", "6");
  EVAL("(p)", "20");
  EVAL("(define q (make-parameter 1))"
       "(parameterize ((p 1) (q 2)) (list (p) (q)))",
       "(2 2)");
  EVAL("(parameterize () 5)", "5");
  EVAL("(define k #f) (define log '())"
       "(parameterize ((q 'inner)) (call/cc (lambda (c) (set! k c)))"
       " (set! log (cons (q) log)))"
       "(if (< (length log) 2) (k 'again)) (list (q) log)",
       "(1 (inner inner))");
  EVAL("(guard (e (#t (q))) (parameterize ((q 'x)) (raise 'oops)))", "1");
  EVAL("(define out (open-output-string))"
       "(parameterize ((current-output-port out)) (display \"hi\")"
       " (write 'there))"
       "(get-output-string out)",
       "\"hithere\"");
  EVAL("(output-port? (current-output-port))", "#t");
  EVAL("(parameterize ((current-output-port 5)) 1)",
       "error: %set-current-output-port!: wrong type of argument 5");
  EVAL("(p 1)", "error: parameter: expected 0 arguments, got (1)");
}

static void test_records(void) {
  EVAL("(define-record-type <point> (make-point x y) point?"
       " (x point-x set-point-x!) (y point-y))"
       "(define pt (make-point 1 2)) pt",
       "#<point>");
  EVAL("(list (point? pt) (point? 5) (point-x pt) (point-y pt))",
       "(#t #f 1 2)");
  EVAL("(set-point-x! pt 10) (point-x pt)", "10");
  EVAL("(point-x 5)", "error: point-x: wrong type of argument 5");
  EVAL("(set-point-x! 'a 1)", "error: set-point-x!: wrong type of argument a");
  EVAL("(make-point 1)", "error: make-point: wrong number of arguments (1)");
  EVAL("(define-record-type node (make-node value) node? (value node-value)"
       " (next node-next set-node-next!))"
       "(define n (make-node 1)) (list (node-value n) (node-next n))",
       "(1 #f)");
  EVAL("(define-record-type <empty> #f empty?) (empty? 1)", "#f");
  EVAL("(define-record-type <point> (make-point x y) point? (x point-x)"
       " (y point-y)) (point? pt)",
       "#f");
  EVAL("(define (f) (define-record-type cell (make-cell v) cell?"
       " (v cell-v)) (cell-v (make-cell 'inside))) (f)",
       "inside");
  EVAL("(define-record-type thing (make-thing a b) thing? (a thing-a)"
       " (b thing-b)) (equal? (make-thing 1 2) (make-thing 1 2))",
       "#f");
}

static void test_promises(void) {
  EVAL("(define count 0) (define pr (delay (begin (set! count"
       " (+ count 1)) 42))) (list (force pr) (force pr) count)",
       "(42 42 1)");
  EVAL("(promise? pr)", "#t");
  EVAL("(promise? 5)", "#f");
  EVAL("(force (make-promise 7))", "7");
  EVAL("(force 8)", "8");
  EVAL("(eq? pr (make-promise pr))", "#t");
  EVAL("(define (stream-loop n) (delay-force (if (= n 0) (delay 'done)"
       " (stream-loop (- n 1))))) (force (stream-loop 100000))",
       "done");
  EVAL("(define x 5) (define p (delay (begin (set! x (+ x 1))"
       " (if (> x 10) x (force p))))) (force p)",
       "11");
  EVAL("(define r (delay (begin (set! count (+ count 1))"
       " (if (> count x) count (force r))))) (set! x 5) (force r)",
       "6");
  EVAL("(define c 0) (define q (delay (begin (set! c (+ c 1)) c)))"
       "(define p (delay-force q)) (list (force p) (force q) c)",
       "(1 1 1)");
  EVAL("(define-syntax my-stream-cons (syntax-rules () ((_ a b)"
       " (cons a (delay b))))) (define (ints n) (my-stream-cons n"
       " (ints (+ n 1)))) (car (force (cdr (force (cdr (ints 0))))))",
       "2");
}

static void test_cond_expand(void) {
  EVAL("(cond-expand (r7rs 'yes) (else 'no))", "yes");
  EVAL("(cond-expand ((and r7rs (not foo)) 'ok) (else 'no))", "ok");
  EVAL("(cond-expand ((or foo ratios) 'ok) (else 'no))", "ok");
  EVAL("(cond-expand ((or foo bar) 'no) (else 'else))", "else");
  EVAL("(cond-expand ((and) 'empty))", "empty");
  EVAL("(cond-expand ((library (scheme base)) 'lib) (else 'no))", "lib");
  EVAL("(cond-expand ((library (srfi 1)) 'lib) (else 'no))", "no");
  EVAL("(cond-expand (foo (undefined syntax here)) (else 'skipped))",
       "skipped");
  EVAL("(cond-expand (full-unicode (define uni 'yes))) uni", "yes");
  EVAL("(cond-expand (foo 1))", "");
  EVAL("(memq 'r7rs (features))",
       "(r7rs exact-closed exact-complex ieee-float full-unicode ratios)");
}

static void write_file(const char *name, const char *text) {
  FILE *f = fopen(name, "w");
  CHECK(f != NULL);
  fputs(text, f);
  CHECK(fclose(f) == 0);
}

static void test_libraries(void) {
  EVAL("(define-library (hidden) (export pub) (import (scheme base))"
       " (begin (define (helper) 1) (define (pub) (+ (helper) 1))))"
       "(import (hidden)) (pub)",
       "2");
  EVAL("(import (hidden)) helper", "error: unbound variable helper");
  EVAL("(define-library (mac) (export m) (import (scheme base))"
       " (begin (define (secret) 'secret)"
       " (define-syntax m (syntax-rules () ((_) (secret))))))"
       "(import (mac)) (let ((secret 'mine)) (m))",
       "secret");
  EVAL("(define-library (counter) (export next! (rename n count))"
       " (import (scheme base))"
       " (begin (define n 0) (define (next!) (set! n (+ n 1)) n)))"
       "(import (counter)) (next!) (next!) count",
       "2");
  EVAL("(set! count 0)", "1:1: syntax error: cannot assign an imported"
                         " variable: (set! count 0)");
  EVAL("(define next! 'mine) (import (prefix (counter) c:))"
       " (list next! (c:next!))",
       "(mine 3)");
  EVAL("(import (only (counter) count)) count", "3");
  EVAL("(import (rename (only (counter) next!) (next! advance)))"
       " (advance)",
       "4");
  EVAL("(import (except (prefix (counter) k-) k-count)) (k-next!)", "5");
  EVAL("(define-library (uses-counter) (export twice-next)"
       " (import (scheme base) (counter))"
       " (begin (define (twice-next) (next!) (next!))))"
       "(import (uses-counter)) (twice-next)",
       "7");
  EVAL("(define-library (feature) (export which) (import (scheme base))"
       " (cond-expand (r7rs (begin (define which 'r7rs)))"
       " (else (begin (define which 'other)))))"
       "(import (feature)) which",
       "r7rs");
  EVAL("(define-library (order) (export value) (import (scheme base))"
       " (begin (define-syntax twice (syntax-rules () ((_ x) (* 2 x)))))"
       " (begin (define value (twice 21))))"
       "(import (order)) value",
       "42");
  EVAL("(define-library (empty)) (import (empty))", "");
  EVAL("(define-library (redefined) (export v) (import (scheme base))"
       " (begin (define v 1)))"
       "(define-library (redefined) (export v) (import (scheme base))"
       " (begin (define v 2)))"
       "(import (redefined)) v",
       "2");
}

static void test_library_errors(void) {
  EVAL("(import (no such library))",
       "1:9: syntax error: library not found: (no such library)");
  EVAL("(import (only (scheme base) nothing))",
       "1:9: syntax error: identifier is not exported: nothing");
  EVAL("(import (rename (scheme base) (nothing x)))",
       "1:9: syntax error: identifier is not exported: nothing");
  EVAL("(import (prefix (scheme base)))",
       "1:9: syntax error: bad import set: (prefix (scheme base))");
  EVAL("(import (only (scheme base) 1))",
       "1:9: syntax error: bad import set: (only (scheme base) 1)");
  EVAL("(import (1.5))", "1:9: syntax error: bad library name: (1.5)");
  EVAL("(import)", "1:1: syntax error: bad import: (import)");
  EVAL("(define-library (undefined) (export missing))",
       "1:1: syntax error: exported identifier is not defined: missing");
  EVAL("(define-library (bad-export) (export (rename a)))",
       "1:30: syntax error: bad export: (rename a)");
  EVAL("(define-library (bad-decl) (frobnicate))",
       "1:28: syntax error: bad library declaration: (frobnicate)");
  EVAL("(define-library (self) (import (self)))",
       "1:32: syntax error: library imports itself: (self)");
  EVAL("(define-library)",
       "1:1: syntax error: bad library definition: (define-library)");
  EVAL("(define (f) (import (scheme base)) 1)",
       "1:13: syntax error: import outside of the top level:"
       " (import (scheme base))");
  EVAL("(list (define-library (x)))",
       "1:7: syntax error: define-library outside of the top level:"
       " (define-library (x))");
  EVAL("(import (counter)) (import (only (no lib) x))",
       "1:28: syntax error: library not found: (no lib)");
  EVAL("(import (undefined))",
       "1:9: syntax error: library not found: (undefined)");
}

static void test_library_files(void) {
  write_file("test_vm_lib.sld", "(define-library (test_vm_lib)\n"
                                "  (export greet)\n"
                                "  (import (scheme base))\n"
                                "  (include \"test_vm_lib_body.scm\"))\n");
  write_file("test_vm_lib_body.scm",
             "(define (greet name) (string-append \"hello \" name))\n");
  EVAL("(import (test_vm_lib)) (greet \"you\")", "\"hello you\"");
  write_file("test_vm_bad.sld", "(define-library (test_vm_bad)\n  (");
  EVAL("(import (test_vm_bad))", "1:9: syntax error: test_vm_bad.sld:2:3:"
                                 " unexpected end of input: (test_vm_bad)");
  write_file("test_vm_other.sld", "(define-library (something_else))");
  EVAL("(import (test_vm_other))",
       "1:9: syntax error: library file does not define it:"
       " (test_vm_other)");
  write_file("test_vm_decls.scm", "(export twice)\n"
                                  "(import (scheme base))\n");
  write_file("test_vm_decl_lib.sld",
             "(define-library (test_vm_decl_lib)\n"
             "  (include-library-declarations \"test_vm_decls.scm\")\n"
             "  (begin (define (twice x) (* 2 x))))\n");
  EVAL("(import (test_vm_decl_lib)) (twice 4)", "8");
  EVAL("(cond-expand ((library (test_vm_lib)) 'yes) (else 'no))", "yes");

  write_file("test_vm_include.scm", "(define included 'yes)\n"
                                    "(define also 'too)\n");
  EVAL("(include \"test_vm_include.scm\") (list included also)", "(yes too)");
  EVAL("(define (f) (include \"test_vm_include.scm\") (list included))"
       "(f)",
       "(yes)");
  write_file("test_vm_include_ci.scm", "(define FOLDED 'Value)\n");
  EVAL("(include-ci \"test_vm_include_ci.scm\") (list folded)", "(value)");
  write_file("test_vm_include_ci_bad.scm", "X)\n");
  EVAL("(include-ci \"test_vm_include_ci_bad.scm\")",
       "1:1: syntax error: test_vm_include_ci_bad.scm:1:2: unexpected ):"
       " (include-ci \"test_vm_include_ci_bad.scm\")");
  write_file("test_vm_include_ci_off.scm", "#!no-fold-case (define Kept 1)\n");
  EVAL("(include-ci \"test_vm_include_ci_off.scm\") Kept", "1");
  EVAL("(include \"test_vm_missing.scm\")",
       "1:1: syntax error: cannot open file \"test_vm_missing.scm\":"
       " (include \"test_vm_missing.scm\")");
  write_file("test_vm_include_bad.scm", "(define a 1)\n(if)\n");
  EVAL("(include \"test_vm_include_bad.scm\")",
       "2:1: syntax error: bad conditional: (if)");
  EVAL("(include 5)", "1:1: syntax error: bad file name: 5");
  EVAL("(include)", "1:1: syntax error: bad include: (include)");

  write_file("test_vm_load.scm",
             "(define loaded 1)\n"
             "(define-syntax inc!\n"
             "  (syntax-rules () ((_ v) (set! v (+ v 1)))))\n"
             "(inc! loaded)\n");
  EVAL("(load \"test_vm_load.scm\") loaded", "2");
  EVAL("(define env (environment '(scheme base)))"
       "(load \"test_vm_load.scm\" env) (eval 'loaded env)",
       "2");
  write_file("test_vm_load_bad.scm", "(define ok 1)\n(if)\n");
  EVAL("(load \"test_vm_load_bad.scm\")", "2:1: error: bad conditional (if)");
  write_file("test_vm_load_read.scm", "(define ok 1)\n)\n");
  EVAL("(guard (e ((read-error? e) (error-object-message e)))"
       " (load \"test_vm_load_read.scm\"))",
       "\"unexpected )\"");

  const char *files[] = {"test_vm_lib.sld",
                         "test_vm_lib_body.scm",
                         "test_vm_bad.sld",
                         "test_vm_other.sld",
                         "test_vm_decls.scm",
                         "test_vm_decl_lib.sld",
                         "test_vm_include.scm",
                         "test_vm_include_ci.scm",
                         "test_vm_include_bad.scm",
                         "test_vm_include_ci_bad.scm",
                         "test_vm_include_ci_off.scm",
                         "test_vm_load.scm",
                         "test_vm_load_bad.scm",
                         "test_vm_load_read.scm"};
  for (size_t k = 0; k < sizeof(files) / sizeof(files[0]); k++)
    CHECK(remove(files[k]) == 0);
}

static void test_environments(void) {
  EVAL("(eval '(+ 1 2) (environment '(scheme base)))", "3");
  EVAL("(eval '(car '(a)) (environment '(only (scheme base) car quote)))", "a");
  EVAL("(eval 'cdr (environment '(only (scheme base) car)))",
       "error: unbound variable cdr");
  EVAL("(eval '(let ((x 1)) (cond (x => (lambda (v) v)))) (environment))", "1");
  EVAL("(eval 'car (environment))", "error: unbound variable car");
  EVAL("(define e (environment '(scheme base))) (eval '(define z 5) e)"
       "(eval 'z e)",
       "5");
  EVAL("(eval '(exact->inexact 1/2) (scheme-report-environment 5))", "0.5");
  EVAL("(eval '(if #t 'yes) (null-environment 5))", "yes");
  EVAL("(scheme-report-environment 7)",
       "error: scheme-report-environment: unsupported version 7");
  EVAL("(environment '(no lib))", "error: library not found (no lib)");
}

static void test_process_context(void) {
  EVAL("(exit)", "exit 0");
  EVAL("(exit 7)", "exit 7");
  EVAL("(exit #f)", "exit 1");
  EVAL("(exit 'other)", "exit 0");
  EVAL("(define trail '()) (dynamic-wind (lambda () #f)"
       " (lambda () (exit 2)) (lambda () (set! trail 'unwound)))",
       "exit 2");
  EVAL("trail", "unwound");
  EVAL("(dynamic-wind (lambda () #f) (lambda () (emergency-exit 3))"
       " (lambda () (set! trail 'again)))",
       "exit 3");
  EVAL("trail", "unwound");
  EVAL("(command-line)", "()");
  char *argv[] = {"program", "first", "s\xC3\xBC\xFF"};
  CHECK_EQ_INT(scheme_vm_set_command_line(vm, 3, argv), SCHEME_OK);
  EVAL("(command-line)", "(\"program\" \"first\" \"s\xC3\xBC\xEF\xBF\xBD\")");
  EVAL("(set-car! (command-line) 'x) (car (command-line))", "\"program\"");
  EVAL("(string? (get-environment-variable \"PATH\"))", "#t");
  EVAL("(get-environment-variable \"NO_SUCH_VARIABLE_HOPEFULLY\")", "#f");
  EVAL("(equal? (cdr (assoc \"PATH\" (get-environment-variables)))"
       " (get-environment-variable \"PATH\"))",
       "#t");
  EVAL("(get-environment-variable 'path)",
       "1:1: error: get-environment-variable: wrong type of argument path");
  EVAL("(exact-integer? (current-jiffy))", "#t");
  EVAL("(jiffies-per-second)", "1000000000");
  EVAL("(let ((a (current-jiffy))) (<= a (current-jiffy)))", "#t");
  EVAL("(and (inexact? (current-second)) (> (current-second) 1e9))", "#t");
}

static void test_deep_requirements(void) {
  char *req = nested("(not ", "r7rs", ")", 100000);
  char *text = malloc(strlen(req) + 64);
  CHECK(text != NULL);
  sprintf(text, "(cond-expand (%s 'even) (else 'odd))", req);
  EVAL(text, "even");
  free(text);
  free(req);
}

/* Inline instructions must agree with calling the procedures. */
static void test_inline(void) {
  EVAL(
      "(define values-to-try"
      " (list 0 1 -1 7 4611686018427387903 -4611686018427387904"
      " 3037000499 3037000500 -3037000500 0.0 -0.0 1.5 -2.5 +inf.0"
      " -inf.0 +nan.0 1/2 (expt 2 70) 1+2i 'a \"s\" '(1 . 2) '()"
      " (vector 1 2) #(3) #f 1e300 -1e-300 4.9e-324 #\\a #\\b \"\" \"\\x3bb;x\""
      " '((1 . 2) 3) '(1 2 3) car (lambda (x) x)))"
      "(define (outcome thunk)"
      " (guard (e ((error-object? e)"
      " (list 'error (error-object-message e)"
      " (error-object-irritants e))))"
      " (thunk)))"
      "(define-syntax mismatches"
      " (syntax-rules ()"
      " ((_ (op ...) (unary ...))"
      " (let ((bad '()))"
      " (for-each"
      " (lambda (a)"
      " (for-each"
      " (lambda (b)"
      " (unless (equal? (outcome (lambda () (op a b)))"
      " (outcome (lambda () (apply op (list a b)))))"
      " (set! bad (cons (list 'op a b) bad)))"
      " ...)"
      " values-to-try)"
      " (unless (equal? (outcome (lambda () (unary a)))"
      " (outcome (lambda () (apply unary (list a)))))"
      " (set! bad (cons (list 'unary a) bad)))"
      " ...)"
      " values-to-try)"
      " bad))))"
      "(mismatches (+ - * / = < > <= >= cons eq? eqv? vector-ref string-ref"
      " char=?)"
      " (zero? car cdr null? pair? not caar cadr cdar cddr symbol? string?"
      " vector? char? number? procedure? vector-length string-length))",
      "()");
  /* As tests of conditionals, which jump at once. */
  EVAL("(define-syntax test-mismatches"
       " (syntax-rules ()"
       " ((_ (op ...) (unary ...))"
       " (let ((bad '()))"
       " (for-each"
       " (lambda (a)"
       " (for-each"
       " (lambda (b)"
       " (unless (equal? (outcome (lambda () (if (op a b) 'yes 'no)))"
       " (outcome (lambda ()"
       " (if (apply op (list a b)) 'yes 'no))))"
       " (set! bad (cons (list 'op a b) bad)))"
       " ...)"
       " values-to-try)"
       " (unless (equal? (outcome (lambda () (if (unary a) 'yes 'no)))"
       " (outcome (lambda ()"
       " (if (apply unary (list a)) 'yes 'no))))"
       " (set! bad (cons (list 'unary a) bad)))"
       " ...)"
       " values-to-try)"
       " bad))))"
       "(test-mismatches (= < > <= >= eq? eqv? char=?)"
       " (zero? null? pair? not symbol? string? vector? char? number?"
       " procedure?))",
       "()");
  /* With a constant second argument. */
  EVAL("(define-syntax constant-mismatches"
       " (syntax-rules ()"
       " ((_ op k ...)"
       " (let ((bad '()))"
       " (for-each"
       " (lambda (a)"
       " (unless (equal? (outcome (lambda () (op a k)))"
       " (outcome (lambda () (apply op (list a k)))))"
       " (set! bad (cons (list 'op a k) bad)))"
       " ...)"
       " values-to-try)"
       " bad))))"
       "(append"
       " (constant-mismatches + 0 1 -1 4611686018427387903 1.5 -0.0 1/2 'a)"
       " (constant-mismatches - 0 1 -4611686018427387904 0.0 1/2 \"s\")"
       " (constant-mismatches * 0 2 3037000500 -0.0 1/2 #f)"
       " (constant-mismatches = 0 1 1.0 +nan.0 1/2 'a)"
       " (constant-mismatches < 0 2 1.5 +inf.0 'a)"
       " (constant-mismatches > 0 -2 -1.5 -inf.0)"
       " (constant-mismatches <= 0 1/2 0.0)"
       " (constant-mismatches >= 7 -0.0 '(1 . 2)))",
       "()");
  /* A procedure calling itself in a tail call. */
  EVAL("(define (once x) (if (= x 0) (once 1 2) x)) (once 0)",
       "1:30: error: once: expected 1 argument, got 2 1 2");
  EVAL("(define (again n)"
       " (define a (if (> n 0) b 1)) (define b 2)"
       " (if (= n 0) (again 1) a))"
       "(guard (e ((error-object? e) (error-object-message e))) (again 0))",
       "\"variable used before its definition\"");
  EVAL("(define (count-down n) (if (= n 0) 'done (count-down (- n 1))))"
       "(count-down 1000000)",
       "done");
  EVAL("(define (first-big l) (cond ((null? l) #f) ((> (car l) 10) (car l))"
       " (else (first-big (cdr l)))))"
       "(list (first-big '(1 20 3)) (first-big '(1 2)))",
       "(20 #f)");
  EVAL("(define (set-all v k x) (outcome (lambda () (vector-set! v k x))))"
       "(map (lambda (k) (set-all (vector 1 2) k 'x)) '(0 2 -1 a))",
       "(#<unspecified> (error \"vector-set!: argument out of range\" (2))"
       " (error \"vector-set!: argument out of range\" (-1))"
       " (error \"vector-set!: wrong type of argument\" (a)))");
  EVAL("(set-all #(1 2) 0 'x)",
       "(error \"vector-set!: object is immutable\" (#(1 2)))");
  EVAL("(define (set-both p)"
       " (list (outcome (lambda () (set-car! p 1)))"
       " (outcome (lambda () (set-cdr! p 2))) p))"
       "(list (set-both (cons 'a 'b)) (set-both 'x) (set-both '(a . b)))",
       "((#<unspecified> #<unspecified> (1 . 2))"
       " ((error \"set-car!: wrong type of argument\" (x))"
       " (error \"set-cdr!: wrong type of argument\" (x)) x)"
       " ((error \"set-car!: object is immutable\" ((a . b)))"
       " (error \"set-cdr!: object is immutable\" ((a . b))) (a . b)))");
  EVAL("(define (second l) (cadr l)) (define saved cadr)"
       "(set! cadr (lambda (l) 'replaced))"
       "(let ((r (second '(1 2)))) (set! cadr saved) (list r (second '(1 2))))",
       "(replaced 2)");
  EVAL("(+ -0.0 -0.0)", "-0.0");
  EVAL("(apply + '(-0.0 -0.0))", "-0.0");
  EVAL("(apply * '(-0.0))", "-0.0");

  /* What the variable holds when the code runs counts. */
  EVAL("(define first car) (define (head x) (first x))"
       "(define a (head '(1 2))) (set! first cdr) (list a (head '(1 2)))",
       "(1 (2))");
  EVAL("(set! first (lambda (x) 'mine)) (head '(1 2))", "mine");
  EVAL("(define (plus a b) (+ a b)) (define saved +)"
       "(set! + (lambda (a b) (list a b))) (define result (plus 1 2))"
       "(set! + saved) (list result (plus 1 2))",
       "((1 2) 3)");
  EVAL("(define-library (shadow) (export add) (import (scheme base))"
       " (begin (define (- a b) 'own) (define (add a b) (- a b))))"
       "(import (shadow)) (add 1 2)",
       "own");

  /* Calls that the instructions leave to the procedures. */
  EVAL("(define (deep n) (if (= n 0) (expt 2 70) (+ 1 (deep (- n 1)))))"
       "(- (deep 100000) (expt 2 70))",
       "100000");
  EVAL("(define (at v) (vector-ref v 5))\n(at (vector 1))",
       "1:16: error: vector-ref: argument out of range 5");
  EVAL("(define (tail-car x) (car x))\n(tail-car 5)",
       "1:22: error: car: wrong type of argument 5");
  EVAL("(let loop ((i 0) (acc 0)) (if (= i 100) acc"
       " (loop (+ i 1) (+ acc 0.5))))",
       "50.0");
}

/* A lambda expression called in place shares the frame of its caller. */
/* Young values stored into objects that collections have made old. */
static void test_old_objects(void) {
  EVAL("(define (churn k)"
       "  (if (> k 0) (begin (make-string 100) (churn (- k 1)))))"
       "(define gv (make-vector 3 #f))"
       "(define gw (make-vector 2 #f))"
       "(define gx (make-vector 2 #f))"
       "(define gl (list 1 2 3))"
       "(define-record-type point (make-point x) point?"
       "  (x point-x set-point-x!))"
       "(define gp (make-point #f))"
       "(define counter"
       "  (let ((n '())) (lambda (x) (set! n (cons x n)) n)))"
       "(define gs #f)"
       "(churn 20000)"
       "(vector-set! gv 0 (list 'a 'b))"
       "(vector-copy! gx 0 (vector (list 'c) (list 'd)))"
       "(vector-fill! gw (list 'e))"
       "(set-car! gl (vector 'f))"
       "(set-cdr! (cdr gl) (list 'g))"
       "(list-set! gl 1 (list 'h))"
       "(set-point-x! gp (string #\\i))"
       "(counter (list 'j))"
       "(set! gs (list 'k))"
       "(define gt (list 'l))"
       "(churn 20000)"
       "(list gv gw gx gl (point-x gp) (counter 'm) gs gt)",
       "(#((a b) #f #f) #((e) (e)) #((c) (d)) (#(f) (h) g) \"i\" (m (j))"
       " (k) (l))");
}

static void test_let_frames(void) {
  EVAL("(let loop ((i 0) (fs '()))"
       " (if (= i 3) (map (lambda (f) (f)) fs)"
       " (loop (+ i 1) (cons (let ((j i)) (lambda () j)) fs))))",
       "(2 1 0)");
  EVAL("(let loop ((i 0) (fs '()))"
       " (if (= i 3) (map (lambda (f) (f)) fs)"
       " (let ((c 0)) (set! c (+ c i))"
       " (loop (+ i 1) (cons (lambda () (set! c (+ c 10)) c) fs)))))",
       "(12 11 10)");
  EVAL("(define k #f)"
       "(let ((n 0)) (let ((x 0))"
       " (call/cc (lambda (c) (set! k c)))"
       " (set! x (+ x 1)) (set! n (+ n 1))"
       " (if (< n 3) (k #f) (list n x))))",
       "(3 3)");
  EVAL("(let ((seen '()))"
       " (let ((x (call/cc (lambda (c) (set! k c) 1))))"
       " (set! seen (cons x seen))"
       " (if (< x 3) (k (+ x 1)) seen)))",
       "(3 2 1)");
  EVAL("(let loop ((n 0) (acc '()))"
       " (if (= n 2) acc"
       " (loop (+ n 1)"
       " (cons (guard (e (#t 'error))"
       " (let () (define a (if (> n 0) b 1)) (define b 2) a))"
       " acc))))",
       "(error 1)");
  EVAL("(let ((x 1)) (let ((x (+ x 1))) (let ((y x)) (list x y))))", "(2 2)");
  EVAL("(define (twice f) (lambda (x) (f (f x))))"
       "(let ((add (let ((n 5)) (lambda (x) (+ x n)))))"
       " ((twice add) 1))",
       "11");
  EVAL("(let ((x 1)) (let-syntax ((get (syntax-rules () ((_) x))))"
       " (let ((x 2)) (list x (get)))))",
       "(2 1)");
  EVAL("(define (sum-to n) (let loop ((i 0) (acc 0))"
       " (if (> i n) acc (let ((sq (* i i))) (loop (+ i 1) (+ acc sq))))))"
       "(sum-to 100000)",
       "333338333350000");
  EVAL("((lambda (x) x))", "1:1: error: procedure: expected 1 argument, got 0");
  EVAL("((lambda (x y) (vector-ref x y)) (vector 1) 3)",
       "1:16: error: vector-ref: argument out of range 3");
}

static void test_garbage(void) {
  /* Collections run while the machine allocates in many ways. */
  EVAL("(define (churn n acc)"
       "  (if (= n 0) (length acc)"
       "    (churn (- n 1)"
       "      (if (= (remainder n 1000) 0) '()"
       "        (cons (vector n (lambda () n) (string-append \"x\" \"y\")"
       "                      (* n 100000000000000000000) (/ n 7))"
       "              acc)))))"
       "(churn 300000 '())",
       "999");
  EVAL("(define (keep n) (if (= n 0) '() (cons (make-string 10 #\\a)"
       "  (keep (- n 1)))))"
       "(string-length (apply string-append (keep 100000)))",
       "1000000");
  EVAL("(define ks '())"
       "(define (capture n) (if (= n 0) 0"
       "  (+ 1 (call/cc (lambda (k) (set! ks (cons k ks)) (capture"
       "  (- n 1)))))))"
       "(capture 1000)",
       "1000");
  EVAL("(length ks)", "1000");
}

static void test_redefinition(void) {
  /* Redefining a variable does not break the standard procedures. */
  EVAL("(define (car x) 'mine) (define (null? x) 'mine)"
       "(define (dynamic-wind a b c) 'mine)"
       "(list (car '(1)) (map (lambda (x) (* x 2)) '(1 2))"
       "      (call/cc (lambda (k)"
       "        (with-exception-handler (lambda (e) (k 'handled))"
       "          (lambda () (raise 'x))))))",
       "(mine (2 4) handled)");
  EVAL("(vector-ref #(1) 5)",
       "1:1: error: vector-ref: argument out of range 5");
}

static void test_apply_from_c(void) {
  scheme_value result, proc, args = scheme_empty_list();
  scheme_syntax_error error;
  const char *text = "(lambda (a b) (list b a))";
  CHECK_EQ_INT(eval_text(text, strlen(text), &proc, &error), SCHEME_OK);
  SCHEME_GC_PROTECT(gc, proc);
  SCHEME_GC_PROTECT(gc, args);
  CHECK(scheme_make_pair(gc, scheme_make_fixnum(2), args, &args));
  CHECK(scheme_make_pair(gc, scheme_make_fixnum(1), args, &args));
  CHECK_EQ_INT(scheme_vm_apply(vm, proc, args, &result), SCHEME_OK);
  CHECK(scheme_is_pair(result) &&
        scheme_is_eq(scheme_car(result), scheme_make_fixnum(2)));
  CHECK_EQ_INT(scheme_vm_apply(vm, proc, scheme_empty_list(), &result),
               SCHEME_ERROR_UNCAUGHT);
  CHECK_EQ_INT(scheme_vm_apply(vm, scheme_make_fixnum(1), args, &result),
               SCHEME_ERROR_UNCAUGHT);
  SCHEME_GC_UNPROTECT(gc, args);
  SCHEME_GC_UNPROTECT(gc, proc);
}

static void test_fresh_machine(void) {
  /* Machines are independent of each other. */
  scheme_vm *other;
  CHECK_EQ_INT(scheme_open_output_string(gc, &ports[1]), SCHEME_OK);
  CHECK_EQ_INT(scheme_vm_new(gc, ports[1], ports[1], ports[1], &other),
               SCHEME_OK);
  scheme_vm *saved = vm;
  EVAL("(define only-here 1) only-here", "1");
  vm = other;
  EVAL("only-here", "error: unbound variable only-here");
  vm = saved;
  scheme_vm_free(other);
  ports[1] = scheme_false();
}

int main(void) {
  gc = scheme_gc_new();
  /* Frequent collections find values that lack a root. */
  scheme__gc_set_nursery_size(gc, 256 * 1024);
  ports[0] = ports[1] = scheme_false();
  SCHEME_GC_PROTECT_ARRAY(gc, ports);
  scheme_value in;
  CHECK_EQ_INT(scheme_open_input_utf8(gc, (const uint8_t *)"", 0, &in),
               SCHEME_OK);
  ports[1] = in;
  CHECK_EQ_INT(scheme_open_output_string(gc, &ports[0]), SCHEME_OK);
  CHECK_EQ_INT(scheme_vm_new(gc, ports[1], ports[0], ports[0], &vm), SCHEME_OK);
  ports[1] = scheme_false();

  test_core_forms();
  test_closures();
  test_errors();
  test_syntax_errors();
  test_tail_calls();
  test_loops();
  test_fuel();
  test_deep_recursion();
  test_continuations();
  test_dynamic_wind();
  test_exceptions();
  test_values();
  test_higher_order();
  test_lists();
  test_equivalence();
  test_numbers();
  test_text();
  test_vectors();
  test_ports();
  test_current_output();
  test_deep_nesting();
  test_derived_forms();
  test_derived_errors();
  test_quasiquote();
  test_macros();
  test_ellipsis();
  test_macro_errors();
  test_deep_expansion();
  test_standard_macros();
  test_guard();
  test_parameters();
  test_records();
  test_promises();
  test_cond_expand();
  test_libraries();
  test_library_errors();
  test_library_files();
  test_environments();
  test_process_context();
  test_deep_requirements();
  test_inline();
  test_let_frames();
  test_old_objects();
  test_garbage();
  test_redefinition();
  test_apply_from_c();
  test_fresh_machine();

  scheme_vm_free(vm);
  SCHEME_GC_UNPROTECT(gc, ports);
  scheme_gc_free(gc);
  return CHECK_DONE();
}
