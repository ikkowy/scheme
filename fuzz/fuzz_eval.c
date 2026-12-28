/*
 * Turns the input into a well-formed program, runs it once as it is and once
 * compiled without optimization and with a collection after every few
 * allocations, and checks that both runs, if neither ran out of memory,
 * print the same. For one program in
 * a few, an instance with limits from the input then runs it form by form,
 * as a host would, a few times over, and the instance must stay usable, keep
 * to its output limit and, after the first times, hold no more after each
 * time than before. Set
 * SCHEME_FUZZ_SHOW to print the program and its output, and
 * SCHEME_FUZZ_PROGRAM to a file to run it instead.
 */
#include "error_object.h"
#include "gc.h"
#include "port.h"
#include "printer.h"
#include "reader.h"
#include "scheme.h"
#include "str.h"
#include "vm.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
  MAX_DEPTH = 7,
  MAX_FORMS = 12,
  MAX_TEXT = 1 << 15,
  MAX_LOCALS = 32,
  MAX_FUNCTIONS = 8,
  MAX_GLOBALS = 8,
  /* Few, as a loop can double shared structure that is written out whole. */
  ROUNDS = 16,
  FUEL = 4000,
  /* Room enough to run out of fuel first, as frames differ in size. */
  STACK_SLOTS = 1 << 23,
  STRESS_EVERY = 3,
  STRESS_NURSERY = 1 << 14,
  /*
   * The memory of the runs compared, ample for the programs made, while one
   * that doubles a string in a loop runs out of it instead of taking long.
   */
  RUN_MEMORY = 4 << 20,
  /* The sandbox's memory limit: what the standard library needs and some. */
  SANDBOX_MEMORY = 256 << 10,
  SANDBOX_MEMORY_STEP = 16 << 10,
  SANDBOX_MEMORY_STEPS = 256,
  SANDBOX_ROUNDS = 4,
  /*
   * Rounds that may leave tables and the stack grown: a round may run out
   * of memory elsewhere than the one before, as those have grown.
   */
  SANDBOX_WARMUP = 2,
  /* One input in so many runs in an instance, which takes the most time. */
  SANDBOX_SHARE = 4
};

/* Gives every definition of a program a small value again. */
static const char FORGET[] =
    "(define point #f) (define make-point #f) (define point? #f)"
    " (define point-x #f) (define set-point-x! #f) (define point-y #f)"
    " (define param #f) (define p1 #f) (define p2 #f) (define v1 #f)"
    " (define s1 #f) (define b1 #f) (define r1 #f) (define swap! #f)"
    " (define my-or #f) (define f0 #f) (define f1 #f) (define f2 #f)"
    " (define f3 #f) (define f4 #f) (define f5 #f) (define f6 #f)"
    " (define f7 #f) (define g0 #f) (define g1 #f) (define g2 #f)"
    " (define g3 #f) (define g4 #f) (define g5 #f) (define g6 #f)"
    " (define g7 #f) (guard (e (#t #f)) (raise #f)) #f";

/* Definitions every program can use. */
static const char PRELUDE[] =
    "(define-record-type point (make-point x y) point? (x point-x set-point-x!)"
    " (y point-y))\n"
    "(define param (make-parameter 10))\n"
    "(define p1 (cons 1 2)) (define p2 (list 1 2 3)) (define v1 (vector 1 2 3))"
    " (define s1 (make-string 3 #\\a)) (define b1 (make-bytevector 3 0))"
    " (define r1 (make-point 1 2))\n"
    "(define-syntax swap! (syntax-rules () ((_ a b) (let ((t a)) (set! a b)"
    " (set! b t)))))\n"
    "(define-syntax my-or (syntax-rules () ((_) #f) ((_ e) e)"
    " ((_ e r ...) (let ((t e)) (if t t (my-or r ...))))))\n";

static const char *const LITERALS[] = {
    "0",
    "1",
    "-1",
    "7",
    "42",
    "4611686018427387903",
    "-4611686018427387904",
    "3037000500",
    "(expt 2 70)",
    "0.0",
    "-0.0",
    "1.5",
    "-2.5",
    "1e300",
    "4.9e-324",
    "+inf.0",
    "+nan.0",
    "1/3",
    "1+2i",
    "#t",
    "#f",
    "'()",
    "'a",
    "'(1 2 3)",
    "'(a . b)",
    "'((1 . 2) (3 . 4))",
    "#(1 2 3)",
    "#u8(1 2 255)",
    "#\\a",
    "#\\x3bb",
    "\"\"",
    "\"abc\"",
    "\"\\x3bb;x\"",
    "(make-point 1 2)",
    "car",
};

/*
 * The types of arguments and results: a for any, n number, i index below 3,
 * l list, p pair, v vector, s string, c char, b bytevector, f procedure of
 * one argument. A * repeats the type before it zero to two times.
 */
typedef struct {
  const char *name;
  const char *args;
  char result;
} primitive;

static const primitive PRIMITIVES[] = {
    {"+", "n*", 'n'},
    {"-", "nn*", 'n'},
    {"*", "n*", 'n'},
    {"/", "nn", 'n'},
    {"=", "nn*", 'a'},
    {"<", "nn*", 'a'},
    {">", "nn", 'a'},
    {"<=", "nn", 'a'},
    {">=", "nn", 'a'},
    {"quotient", "nn", 'n'},
    {"remainder", "nn", 'n'},
    {"modulo", "nn", 'n'},
    {"abs", "n", 'n'},
    {"min", "nn*", 'n'},
    {"max", "nn*", 'n'},
    {"gcd", "n*", 'n'},
    {"zero?", "n", 'a'},
    {"exact", "n", 'n'},
    {"inexact", "n", 'n'},
    {"floor", "n", 'n'},
    {"round", "n", 'n'},
    {"sqrt", "n", 'n'},
    {"exact-integer?", "a", 'a'},
    {"number->string", "n", 's'},
    {"string->number", "s", 'n'},
    {"car", "p", 'a'},
    {"cdr", "p", 'a'},
    {"cons", "aa", 'p'},
    {"list", "a*", 'l'},
    {"length", "l", 'i'},
    {"append", "l*", 'l'},
    {"reverse", "l", 'l'},
    {"list-tail", "li", 'l'},
    {"list-ref", "li", 'a'},
    {"list-copy", "l", 'l'},
    {"memv", "al", 'a'},
    {"member", "al", 'a'},
    {"assq", "al", 'a'},
    {"assoc", "al", 'a'},
    {"caar", "p", 'a'},
    {"cadr", "p", 'a'},
    {"cdar", "p", 'a'},
    {"cddr", "p", 'a'},
    {"null?", "a", 'a'},
    {"pair?", "a", 'a'},
    {"list?", "a", 'a'},
    {"set-car!", "pa", 'a'},
    {"set-cdr!", "pa", 'a'},
    {"eq?", "aa", 'a'},
    {"eqv?", "aa", 'a'},
    {"equal?", "aa", 'a'},
    {"not", "a", 'a'},
    {"symbol?", "a", 'a'},
    {"string?", "a", 'a'},
    {"vector?", "a", 'a'},
    {"char?", "a", 'a'},
    {"number?", "a", 'a'},
    {"procedure?", "a", 'a'},
    {"boolean?", "a", 'a'},
    {"vector", "a*", 'v'},
    {"make-vector", "ia", 'v'},
    {"vector-ref", "vi", 'a'},
    {"vector-set!", "via", 'a'},
    {"vector-length", "v", 'i'},
    {"vector->list", "v", 'l'},
    {"list->vector", "l", 'v'},
    {"vector-fill!", "va", 'a'},
    {"vector-copy", "v", 'v'},
    {"vector-append", "v*", 'v'},
    {"make-string", "ic", 's'},
    {"string", "c*", 's'},
    {"string-length", "s", 'i'},
    {"string-ref", "si", 'c'},
    {"string-set!", "sic", 'a'},
    {"substring", "sii", 's'},
    {"string-append", "s*", 's'},
    {"string->list", "s", 'l'},
    {"list->string", "l", 's'},
    {"string-copy", "s", 's'},
    {"string=?", "ss", 'a'},
    {"string<?", "ss", 'a'},
    {"string-upcase", "s", 's'},
    {"symbol->string", "a", 's'},
    {"string->symbol", "s", 'a'},
    {"char->integer", "c", 'n'},
    {"integer->char", "i", 'c'},
    {"char=?", "cc", 'a'},
    {"char<?", "cc", 'a'},
    {"bytevector", "i*", 'b'},
    {"bytevector-u8-ref", "bi", 'n'},
    {"bytevector-u8-set!", "bii", 'a'},
    {"utf8->string", "b", 's'},
    {"string->utf8", "s", 'b'},
    {"apply", "fl", 'a'},
    {"map", "fl", 'l'},
    {"for-each", "fl", 'a'},
    {"vector-map", "fv", 'v'},
    {"values", "a*", 'a'},
    {"error", "sa*", 'a'},
    {"raise", "a", 'a'},
    {"error-object?", "a", 'a'},
    {"point?", "a", 'a'},
    {"point-x", "a", 'a'},
    {"set-point-x!", "aa", 'a'},
    {"param", "", 'a'},
    {"force", "a", 'a'},
    {"make-promise", "a", 'a'},
    {"write-string", "s", 'a'},
    {"display", "a", 'a'},
};

/* Simple expressions of each type, many of them freshly allocated. */
static const char *const TYPED[][6] = {
    {"n", "0", "-7", "1.5", "(expt 2 70)", "1/3"},
    {"i", "0", "1", "2", "1", "0"},
    {"l", "p2", "'()", "(list 1 2 3)", "'(1 2 3)", "(list p1 v1)"},
    {"p", "p1", "p2", "(cons 1 2)", "(list 1 2)", "'(a . b)"},
    {"v", "v1", "(vector 1 2 3)", "#(1 2 3)", "(make-vector 3 p1)", "v1"},
    {"s", "s1", "\"abc\"", "(make-string 3 #\\x3bb)", "(string #\\a)", "s1"},
    {"c", "#\\a", "#\\x3bb", "#\\space", "#\\a", "#\\z"},
    {"b", "b1", "(bytevector 1 2 3)", "#u8(1 2 255)", "b1", "b1"},
    {"f", "car", "cadr", "(lambda (x) (cons x x))", "list", "vector"},
};

#define COUNT(a) (sizeof(a) / sizeof((a)[0]))

typedef struct {
  const uint8_t *data;
  size_t size, pos;
  char *text;
  size_t len;
  int locals; /* variables in scope, named v0, v1, ... */
  int names;  /* local names handed out so far */
  int local[MAX_LOCALS];
  int functions; /* top-level functions f0, f1, ... */
  int arity[MAX_FUNCTIONS];
  int globals; /* top-level variables g0, g1, ... */
} gen;

/* The next input byte, or 0 once they are used up. */
static unsigned next(gen *g) {
  return g->pos < g->size ? g->data[g->pos++] : 0;
}

static unsigned choose(gen *g, unsigned n) { return next(g) % n; }

static void emit(gen *g, const char *format, ...) {
  if (g->len >= MAX_TEXT)
    return;
  va_list ap;
  va_start(ap, format);
  int n = vsnprintf(g->text + g->len, MAX_TEXT - g->len, format, ap);
  va_end(ap);
  if (n > 0)
    g->len += (size_t)n < MAX_TEXT - g->len ? (size_t)n : MAX_TEXT - g->len;
}

/* Brings a new local into scope and returns its number. */
static int bind(gen *g) {
  int v = g->names++;
  if (g->locals < MAX_LOCALS)
    g->local[g->locals++] = v;
  return v;
}

static void expression(gen *g, int depth);

static void body(gen *g, int depth) {
  unsigned n = 1 + choose(g, 2);
  for (unsigned k = 0; k < n; k++) {
    emit(g, " ");
    expression(g, depth + 1);
  }
}

/* Mutable data that every program has, and that grows old in collections. */
static const char *const DATA[] = {"p1", "p2", "v1", "s1", "b1", "r1"};

static void variable(gen *g) {
  unsigned kind = choose(g, 4);
  if (kind == 3)
    emit(g, "%s", DATA[choose(g, COUNT(DATA))]);
  else if (kind == 0 && g->locals > 0)
    emit(g, "v%d", g->local[choose(g, (unsigned)g->locals)]);
  else if (kind == 1 && g->globals > 0)
    emit(g, "g%u", choose(g, (unsigned)g->globals));
  else
    emit(g, "%s", LITERALS[choose(g, COUNT(LITERALS))]);
}

static void typed(gen *g, char type, int depth);

/* Calls the primitive with arguments of its types. */
static void call(gen *g, const primitive *p, int depth) {
  emit(g, "(%s", p->name);
  for (const char *t = p->args; *t != '\0'; t++) {
    if (t[1] == '*') {
      for (unsigned k = choose(g, 3); k > 0; k--) {
        emit(g, " ");
        typed(g, *t, depth + 1);
      }
      t++;
    } else {
      emit(g, " ");
      typed(g, *t, depth + 1);
    }
  }
  emit(g, ")");
}

static void call_primitive(gen *g, int depth) {
  call(g, &PRIMITIVES[choose(g, COUNT(PRIMITIVES))], depth);
}

/* An expression that most likely has the type. */
static void typed(gen *g, char type, int depth) {
  const char *const *simple = NULL;
  for (size_t k = 0; k < COUNT(TYPED); k++) {
    if (TYPED[k][0][0] == type)
      simple = &TYPED[k][1];
  }
  if (simple == NULL || choose(g, 8) == 0) {
    expression(g, depth);
    return;
  }
  if (depth >= MAX_DEPTH || g->pos >= g->size || choose(g, 2) == 0) {
    emit(g, "%s", simple[choose(g, 5)]);
    return;
  }
  const primitive *matching[COUNT(PRIMITIVES)];
  size_t n = 0;
  for (size_t k = 0; k < COUNT(PRIMITIVES); k++) {
    if (PRIMITIVES[k].result == type)
      matching[n++] = &PRIMITIVES[k];
  }
  if (n == 0 || choose(g, 4) == 0) {
    emit(g, "(if ");
    expression(g, depth + 1);
    emit(g, " ");
    typed(g, type, depth + 1);
    emit(g, " ");
    typed(g, type, depth + 1);
    emit(g, ")");
    return;
  }
  call(g, matching[choose(g, (unsigned)n)], depth);
}

static void lambda(gen *g, int depth) {
  int saved = g->locals;
  unsigned params = choose(g, 3);
  emit(g, "(lambda (");
  for (unsigned k = 0; k < params; k++)
    emit(g, "%sv%d", k > 0 ? " " : "", bind(g));
  emit(g, ")");
  body(g, depth);
  emit(g, ")");
  g->locals = saved;
}

/* Stores a fresh object into old data, which the write barrier must see. */
static void mutate(gen *g, int depth) {
  static const char *const STORES[] = {
      "(set-car! p1 ", "(set-cdr! p2 ", "(vector-set! v1 1 ",
      "(set-point-x! r1 ", "(vector-fill! v1 "};
  static const char FRESH[] = "lpvsf";
  unsigned k = choose(g, COUNT(STORES) + 1);
  if (k == COUNT(STORES)) {
    if (g->globals == 0) {
      typed(g, 'p', depth + 1);
      return;
    }
    emit(g, "(set! g%u ", choose(g, (unsigned)g->globals));
  } else {
    emit(g, "%s", STORES[k]);
  }
  typed(g, FRESH[choose(g, sizeof(FRESH) - 1)], depth + 1);
  emit(g, ")");
}

static void special(gen *g, int depth) {
  int saved = g->locals;
  unsigned kind = choose(g, 26);
  if (kind >= 22) {
    mutate(g, depth);
    return;
  }
  switch (kind) {
  case 0:
    emit(g, "(if ");
    expression(g, depth + 1);
    emit(g, " ");
    expression(g, depth + 1);
    emit(g, " ");
    expression(g, depth + 1);
    emit(g, ")");
    break;
  case 1:
  case 2: {
    static const char *const LETS[] = {"let", "let*", "letrec"};
    unsigned n = 1 + choose(g, 3);
    const char *let = LETS[choose(g, 3)];
    int vars[3];
    for (unsigned k = 0; k < n; k++)
      vars[k] = g->names++;
    emit(g, "(%s (", let);
    for (unsigned k = 0; k < n; k++) {
      emit(g, "(v%d ", vars[k]);
      if (choose(g, 3) == 0)
        lambda(g, depth + 1);
      else
        expression(g, depth + 1);
      emit(g, ")");
      if (g->locals < MAX_LOCALS && strcmp(let, "let") != 0)
        g->local[g->locals++] = vars[k];
    }
    emit(g, ")");
    for (unsigned k = 0; k < n && strcmp(let, "let") == 0; k++) {
      if (g->locals < MAX_LOCALS)
        g->local[g->locals++] = vars[k];
    }
    body(g, depth);
    emit(g, ")");
    break;
  }
  case 3: {
    /*
     * A loop that ends after a few rounds, maybe with an inner loop that
     * goes on with the outer one. Sometimes the loop's name is a variable
     * of the body as well.
     */
    int loop = g->names++, i = g->names++, acc = g->names++;
    emit(g, "(let v%d ((v%d 0) (v%d ", loop, i, acc);
    expression(g, depth + 1);
    emit(g, ")) (if (< v%d %u) ", i, choose(g, ROUNDS));
    g->local[g->locals++] = i;
    g->local[g->locals++] = acc;
    if (choose(g, 4) == 0)
      g->local[g->locals++] = loop;
    if (choose(g, 3) == 0) {
      int inner = g->names++, j = g->names++;
      emit(g, "(let v%d ((v%d 0)) (if (< v%d %u) (v%d (+ v%d 1)) ", inner, j, j,
           choose(g, 4), inner, j);
      g->local[g->locals++] = j;
      emit(g, "(v%d (+ v%d 1) ", loop, i);
      expression(g, depth + 1);
      emit(g, "))) v%d))", acc);
    } else {
      emit(g, "(v%d (+ v%d 1) ", loop, i);
      expression(g, depth + 1);
      emit(g, ") v%d))", acc);
    }
    break;
  }
  case 4:
    emit(g, "(");
    lambda(g, depth);
    for (unsigned k = choose(g, 3); k > 0; k--) {
      emit(g, " ");
      expression(g, depth + 1);
    }
    emit(g, ")");
    break;
  case 5:
    if (g->locals > 0) {
      emit(g, "(begin (set! v%d ", g->local[choose(g, (unsigned)g->locals)]);
      expression(g, depth + 1);
      emit(g, ")");
      body(g, depth);
      emit(g, ")");
    } else {
      emit(g, "(begin");
      body(g, depth);
      emit(g, ")");
    }
    break;
  case 6: {
    static const char *const FORMS[] = {"and", "or", "when", "unless", "my-or"};
    emit(g, "(%s ", FORMS[choose(g, COUNT(FORMS))]);
    expression(g, depth + 1);
    body(g, depth);
    emit(g, ")");
    break;
  }
  case 7:
    emit(g, "(cond (");
    expression(g, depth + 1);
    body(g, depth);
    emit(g, ") (else");
    body(g, depth);
    emit(g, "))");
    break;
  case 8:
    emit(g, "(case ");
    expression(g, depth + 1);
    emit(g, " ((1 a #\\a) ");
    expression(g, depth + 1);
    emit(g, ") (else ");
    expression(g, depth + 1);
    emit(g, "))");
    break;
  case 9: {
    int k = bind(g);
    emit(g, "(call/cc (lambda (v%d)", k);
    body(g, depth);
    emit(g, " (v%d ", k);
    expression(g, depth + 1);
    emit(g, ")))");
    break;
  }
  case 10:
    emit(g, "(dynamic-wind (lambda () ");
    expression(g, depth + 1);
    emit(g, ") (lambda ()");
    body(g, depth);
    emit(g, ") (lambda () ");
    expression(g, depth + 1);
    emit(g, "))");
    break;
  case 11: {
    int e = g->names++;
    emit(g,
         "(guard (v%d ((error-object? v%d) (list (error-object-message v%d)"
         " (error-object-irritants v%d))) (#t (list 'raised v%d)))",
         e, e, e, e, e);
    body(g, depth);
    emit(g, ")");
    break;
  }
  case 12:
    if (g->functions > 0) {
      unsigned f = choose(g, (unsigned)g->functions);
      emit(g, "(f%u", f);
      for (int k = 0; k < g->arity[f]; k++) {
        emit(g, " ");
        expression(g, depth + 1);
      }
      emit(g, ")");
    } else {
      call_primitive(g, depth);
    }
    break;
  case 13:
    emit(g, "(call-with-values (lambda () (values ");
    expression(g, depth + 1);
    emit(g, " ");
    expression(g, depth + 1);
    emit(g, ")) list)");
    break;
  case 14:
    emit(g, "`(a ,");
    expression(g, depth + 1);
    emit(g, " ,@(list ");
    expression(g, depth + 1);
    emit(g, "))");
    break;
  case 15: {
    int i = g->names++, acc = g->names++;
    emit(g, "(do ((v%d 0 (+ v%d 1)) (v%d '() (cons ", i, i, acc);
    g->local[g->locals++] = i;
    g->local[g->locals++] = acc;
    expression(g, depth + 1);
    emit(g, " v%d))) ((>= v%d %u) v%d))", acc, i, choose(g, ROUNDS), acc);
    break;
  }
  case 16:
    emit(g, "(parameterize ((param ");
    expression(g, depth + 1);
    emit(g, "))");
    body(g, depth);
    emit(g, ")");
    break;
  case 17: {
    int p = g->names++;
    emit(g, "(let ((v%d (open-output-string))) (write ", p);
    expression(g, depth + 1);
    emit(g, " v%d) (get-output-string v%d))", p, p);
    break;
  }
  case 18:
    emit(g, "(with-exception-handler (lambda (c) ");
    expression(g, depth + 1);
    emit(g, ") (lambda () (+ 1 (raise-continuable ");
    expression(g, depth + 1);
    emit(g, "))))");
    break;
  case 19:
    emit(g, "(let-values (((v%d . v%d) (values ", g->names, g->names + 1);
    g->names += 2;
    expression(g, depth + 1);
    emit(g, " ");
    expression(g, depth + 1);
    emit(g, ")))");
    g->local[g->locals++] = g->names - 2;
    g->local[g->locals++] = g->names - 1;
    body(g, depth);
    emit(g, ")");
    break;
  case 20:
    if (g->locals >= 2) {
      emit(g, "(begin (swap! v%d v%d)",
           g->local[choose(g, (unsigned)g->locals)],
           g->local[choose(g, (unsigned)g->locals)]);
      body(g, depth);
      emit(g, ")");
    } else {
      emit(g, "(delay ");
      expression(g, depth + 1);
      emit(g, ")");
    }
    break;
  default: {
    int f = bind(g);
    emit(g, "(let ((v%d (case-lambda ((v%d) v%d) ((v%d v%d . v%d) ", f,
         g->names, g->names, g->names + 1, g->names + 2, g->names + 3);
    int a = g->names + 1, b = g->names + 2, r = g->names + 3;
    g->names += 4;
    int inner = g->locals;
    g->local[g->locals++] = a;
    g->local[g->locals++] = b;
    g->local[g->locals++] = r;
    expression(g, depth + 1);
    g->locals = inner;
    emit(g, ")))) (list (v%d 1) (v%d ", f, f);
    expression(g, depth + 1);
    emit(g, " ");
    expression(g, depth + 1);
    emit(g, ")))");
    break;
  }
  }
  g->locals = saved;
}

static void expression(gen *g, int depth) {
  if (g->locals > MAX_LOCALS - 4) {
    variable(g);
    return;
  }
  unsigned kind = depth >= MAX_DEPTH || g->pos >= g->size ? 0 : choose(g, 8);
  if (kind <= 1)
    variable(g);
  else if (kind <= 4)
    call_primitive(g, depth);
  else
    special(g, depth);
}

static void program(gen *g) {
  emit(g, "%s", PRELUDE);
  for (int k = 0; k < MAX_FORMS && g->pos < g->size; k++) {
    g->locals = 0;
    unsigned kind = choose(g, 4);
    if (kind == 0 && g->functions < MAX_FUNCTIONS) {
      int f = g->functions;
      int params = (int)choose(g, 3);
      emit(g, "(define (f%d", f);
      for (int p = 0; p < params; p++)
        emit(g, " v%d", bind(g));
      emit(g, ")");
      /* Visible inside, for recursion. */
      g->arity[f] = params;
      g->functions++;
      body(g, 0);
      emit(g, ")\n");
    } else if (kind == 1 && g->globals < MAX_GLOBALS) {
      emit(g, "(define g%d ", g->globals);
      expression(g, 0);
      g->globals++;
      emit(g, ")\n");
    } else {
      expression(g, 0);
      emit(g, "\n");
    }
  }
}

static scheme_status say(scheme_gc *gc, scheme_value out, const char *text) {
  return scheme_write_utf8(gc, out, (const uint8_t *)text, strlen(text));
}

/* Appends the label and the written v to the transcript port. */
static scheme_status note(scheme_gc *gc, scheme_value out, const char *label,
                          scheme_value v) {
  /* Writing may collect. */
  SCHEME_GC_PROTECT(gc, v);
  scheme_status s = say(gc, out, label);
  if (s == SCHEME_OK && scheme_is_error_object(v)) {
    s = scheme_write(gc, scheme_error_object_message(v), out, SCHEME_WRITE);
    if (s == SCHEME_OK)
      s = say(gc, out, " ");
    if (s == SCHEME_OK)
      v = scheme_error_object_irritants(v);
  }
  if (s == SCHEME_OK)
    s = scheme_write(gc, v, out, SCHEME_WRITE);
  if (s == SCHEME_OK)
    s = scheme_newline(gc, out);
  SCHEME_GC_UNPROTECT(gc, v);
  return s;
}

/*
 * Runs the program and returns what it printed, malloc'd, or NULL if memory
 * ran out, which makes the comparison moot.
 */
static char *run(const char *text, size_t len, bool checked, size_t *out_len) {
  scheme__compiler_optimizes = !checked;
  scheme_gc *gc = scheme_gc_new();
  if (gc == NULL)
    return NULL;
  /* The input, the transcript, the empty current input and a datum. */
  scheme_value v[4] = {scheme_false(), scheme_false(), scheme_false(),
                       scheme_false()};
  SCHEME_GC_PROTECT_ARRAY(gc, v);
  scheme_vm *vm = NULL;
  char *result = NULL;
  scheme_status s =
      scheme_open_input_utf8(gc, (const uint8_t *)text, len, &v[0]);
  if (s == SCHEME_OK)
    s = scheme_open_output_string(gc, &v[1]);
  if (s == SCHEME_OK)
    s = scheme_open_input_utf8(gc, (const uint8_t *)"", 0, &v[2]);
  if (s == SCHEME_OK)
    s = scheme_vm_new(gc, v[2], v[1], v[1], &vm);
  if (s != SCHEME_OK)
    goto done;
  scheme__vm_set_fuel(vm, FUEL);
  scheme__vm_set_stack_limit(vm, STACK_SLOTS);
  scheme__gc_set_limit(gc, RUN_MEMORY);
  if (checked) {
    /* Small spaces keep the many collections cheap. */
    scheme__gc_set_nursery_size(gc, STRESS_NURSERY);
    scheme__gc_set_stress(gc, STRESS_EVERY);
  }

  for (;;) {
    scheme_read_error read_error;
    s = scheme_read(gc, v[0], NULL, &v[3], &read_error);
    if (s != SCHEME_OK || scheme_is_eof(v[3]))
      break;
    scheme_value value;
    scheme_syntax_error syntax_error;
    s = scheme_vm_eval(vm, v[3], NULL, &value, &syntax_error);
    if (s == SCHEME_OK)
      s = note(gc, v[1], "= ", value);
    else if (s == SCHEME_ERROR_UNCAUGHT)
      s = note(gc, v[1], "raised ", scheme_vm_raised(vm));
    else if (s == SCHEME_ERROR_SYNTAX)
      s = say(gc, v[1], "syntax error\n");
    else if (s == SCHEME_ERROR_STEP_LIMIT)
      s = say(gc, v[1], "out of fuel\n");
    if (s != SCHEME_OK)
      break;
  }
  if (s == SCHEME_OK || s == SCHEME_EXIT) {
    scheme__gc_set_stress(gc, 0);
    if (scheme_get_output_string(gc, v[1], &v[3]) == SCHEME_OK) {
      *out_len = scheme_string_utf8_length(v[3]);
      result = malloc(*out_len + 1);
      if (result != NULL) {
        scheme_string_to_utf8(v[3], (uint8_t *)result);
        result[*out_len] = '\0';
      }
    }
  }
done:
  scheme_vm_free(vm);
  SCHEME_GC_UNPROTECT(gc, v);
  scheme_gc_free(gc);
  return result;
}

/* Counts the output of an evaluation against its limit. */
typedef struct {
  size_t written;
  size_t limit;
} sink;

static bool count_output(void *data, scheme_stream stream, const char *text,
                         size_t len) {
  (void)stream;
  (void)text;
  sink *out = data;
  out->written += len;
  if (out->limit != 0 && out->written > out->limit) {
    fprintf(stderr, "%zu bytes written beyond a limit of %zu\n", out->written,
            out->limit);
    abort();
  }
  return true;
}

static void sandbox_failure(const char *what, scheme_result r,
                            const char *out) {
  fprintf(stderr, "%s: ended by %d: %s\n", what, (int)r,
          out != NULL ? out : "(no text)");
  abort();
}

/* Evaluates len bytes of text and checks how it ended. */
static scheme_result sandbox_eval(scheme_instance *instance, sink *out,
                                  const char *text, size_t len) {
  out->written = 0;
  char *result;
  scheme_result r = scheme_instance_eval(instance, text, len, &result);
  if (result == NULL || r > SCHEME_RESULT_EXIT ||
      (r == SCHEME_RESULT_OUT_OF_MEMORY &&
       strcmp(result, "out of memory") != 0) ||
      (r == SCHEME_RESULT_OUTPUT_LIMIT &&
       strcmp(result, "output limit reached") != 0))
    sandbox_failure("sandboxed run", r, result);
  free(result);
  return r;
}

/*
 * Runs the program in an instance, a line, which holds a form or a few, at
 * a time, as often as SANDBOX_ROUNDS, with limits from seed.
 */
static void run_sandboxed(const char *text, size_t len, uint32_t seed) {
  if (seed / SANDBOX_MEMORY_STEPS / 8 % SANDBOX_SHARE != 0)
    return;
  sink out = {0, 0};
  scheme_config config = {0};
  config.memory_limit =
      SANDBOX_MEMORY + seed % SANDBOX_MEMORY_STEPS * SANDBOX_MEMORY_STEP;
  seed /= SANDBOX_MEMORY_STEPS;
  config.step_limit = FUEL;
  config.output_limit = out.limit = seed % 2 == 0 ? 1 << 12 : 1 << 6;
  config.number_bits = seed / 2 % 2 == 0 ? 0 : 4096;
  config.stack_limit = seed / 4 % 2 == 0 ? 0 : 1 << 10;
  /* Never all zeros, which would take a key from the clock. */
  config.hash_key[0] = seed;
  config.hash_key[1] = 1;
  config.write = count_output;
  config.data = &out;
  scheme_instance *instance = scheme_instance_new(&config);
  if (instance == NULL)
    return;
  /* So that every round starts alike. */
  sandbox_eval(instance, &out, FORGET, strlen(FORGET));
  size_t held = SIZE_MAX;
  for (int round = 0; round < SANDBOX_ROUNDS; round++) {
    for (size_t at = 0; at < len;) {
      const char *end = memchr(text + at, '\n', len - at);
      size_t n = end != NULL ? (size_t)(end - (text + at)) + 1 : len - at;
      sandbox_eval(instance, &out, text + at, n);
      at += n;
    }
    /* Whatever happened, the instance goes on. */
    char *result;
    scheme_result r =
        scheme_instance_eval(instance, "(car (list 3))", 14, &result);
    if (r != SCHEME_RESULT_OUT_OF_MEMORY &&
        (r != SCHEME_RESULT_OK || result == NULL || strcmp(result, "3\n") != 0))
      sandbox_failure("after the run", r, result);
    free(result);
    /* Without its definitions, the program leaves nothing behind. */
    if (sandbox_eval(instance, &out, FORGET, strlen(FORGET)) !=
        SCHEME_RESULT_OK)
      continue;
    size_t now = scheme_instance_memory(instance);
    if (getenv("SCHEME_FUZZ_SHOW") != NULL)
      fprintf(stderr, "round %d: %zu bytes, %zu before\n", round, now, held);
    if (round >= SANDBOX_WARMUP && now > held) {
      fprintf(stderr, "round %d: %zu bytes held, %zu before\n", round, now,
              held);
      abort();
    }
    held = now;
  }
  scheme_instance_free(instance);
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
  gen g = {.data = data, .size = size, .text = malloc(MAX_TEXT + 1)};
  if (g.text == NULL)
    return 0;
  program(&g);
  /* Replaces the program with the text of a file, to examine it. */
  const char *path = getenv("SCHEME_FUZZ_PROGRAM");
  FILE *f = path != NULL ? fopen(path, "rb") : NULL;
  if (f != NULL) {
    g.len = fread(g.text, 1, MAX_TEXT, f);
    fclose(f);
  }
  if (getenv("SCHEME_FUZZ_SHOW") != NULL)
    fprintf(stderr, "%.*s", (int)g.len, g.text);

  size_t plain_len = 0, checked_len = 0;
  char *plain = run(g.text, g.len, false, &plain_len);
  char *checked = plain != NULL ? run(g.text, g.len, true, &checked_len) : NULL;
  if (getenv("SCHEME_FUZZ_SHOW") != NULL && plain != NULL)
    fprintf(stderr, "----\n%s", plain);
  if (plain != NULL && checked != NULL &&
      (plain_len != checked_len || memcmp(plain, checked, plain_len) != 0)) {
    fprintf(stderr, "optimized run:\n%s\nchecked run:\n%s\n", plain, checked);
    abort();
  }
  free(plain);
  free(checked);
  uint32_t seed = 0;
  for (size_t k = size > 4 ? size - 4 : 0; k < size; k++)
    seed = seed << 8 | data[k];
  run_sandboxed(g.text, g.len, seed);
  free(g.text);
  return 0;
}
