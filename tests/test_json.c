#include "check.h"
#include "json.h"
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

/* Procedures that the checks share. */
static const char HELPERS[] =
    "(import (scheme base) (scheme write) (scheme char) (srfi 180))"
    "(define (r text) (json-read (open-input-string text)))"
    "(define (w obj) (let ((out (open-output-string)))"
    "  (json-write obj out) (get-output-string out)))"
    "(define (rw text) (w (r text)))"
    "(define (reason thunk)"
    "  (guard (e ((json-error? e) (json-error-reason e))) (thunk) 'none))"
    "(define (tokens text)"
    "  (let ((g (json-generator (open-input-string text))))"
    "    (let loop ((acc '()))"
    "      (let ((t (g)))"
    "        (if (eof-object? t) (reverse acc) (loop (cons t acc)))))))"
    "(define (chars text)"
    "  (let ((port (open-input-string text))) (lambda () (read-char port))))"
    "(define (all gen)"
    "  (let loop ((acc '()))"
    "    (let ((v (gen))) (if (eof-object? v) (reverse acc)"
    "                         (loop (cons v acc))))))";

static scheme_instance *with_json(const scheme_config *config) {
  scheme_instance *instance = scheme_instance_new(config);
  CHECK(instance != NULL);
  char *why;
  CHECK_EQ_INT(scheme_instance_add_module(instance, scheme_json(), &why),
               SCHEME_RESULT_OK);
  if (why != NULL)
    fprintf(stderr, "  got: %s\n", why);
  free(why);
  char *text;
  CHECK_EQ_INT(
      scheme_instance_eval(instance, HELPERS, sizeof(HELPERS) - 1, &text),
      SCHEME_RESULT_OK);
  free(text);
  return instance;
}

static void test_read(scheme_instance *a) {
  CHECK_EVAL(a, "(r \"1\")", SCHEME_RESULT_OK, "1\n");
  CHECK_EVAL(a, "(r \"-0\")", SCHEME_RESULT_OK, "0\n");
  CHECK_EVAL(a, "(r \"2.5\")", SCHEME_RESULT_OK, "2.5\n");
  CHECK_EVAL(a, "(r \"1E2\")", SCHEME_RESULT_OK, "100.0\n");
  CHECK_EVAL(a, "(r \"-1.5e-1\")", SCHEME_RESULT_OK, "-0.15\n");
  CHECK_EVAL(a, "(r \"123456789012345678901234567890\")", SCHEME_RESULT_OK,
             "123456789012345678901234567890\n");
  CHECK_EVAL(a, "(r \"true\")", SCHEME_RESULT_OK, "#t\n");
  CHECK_EVAL(a, "(r \"false\")", SCHEME_RESULT_OK, "#f\n");
  CHECK_EVAL(a, "(r \"null\")", SCHEME_RESULT_OK, "null\n");
  CHECK_EVAL(a, "(json-null? (r \"null\"))", SCHEME_RESULT_OK, "#t\n");
  CHECK_EVAL(a, "(r \"\\\"a\\\\n\\\\u00e9\\\\ud83d\\\\ude00\\\\/\\\"\")",
             SCHEME_RESULT_OK, "\"a\\n\xc3\xa9\xf0\x9f\x98\x80/\"\n");
  CHECK_EVAL(a, "(r \"\\\"\\\\u0000\\\"\")", SCHEME_RESULT_OK, "\"\\x0;\"\n");
  CHECK_EVAL(a, "(r \" [ 1 , [ ] , { } ] \")", SCHEME_RESULT_OK,
             "#(1 #() ())\n");
  CHECK_EVAL(a, "(r \"{\\\"a\\\": 1, \\\"b\\\": [true], \\\"a\\\": null}\")",
             SCHEME_RESULT_OK, "((a . 1) (b . #(#t)) (a . null))\n");
  CHECK_EVAL(a, "(r \"\")", SCHEME_RESULT_OK, "#<eof>\n");
  CHECK_EVAL(a, "(r \"  \\n \")", SCHEME_RESULT_OK, "#<eof>\n");
  /* One text at a time, leaving the rest. */
  CHECK_EVAL(a,
             "(let ((p (open-input-string \"42 [1]{}\")))"
             "  (list (json-read p) (json-read p) (json-read p)"
             "        (json-read p)))",
             SCHEME_RESULT_OK, "(42 #(1) () #<eof>)\n");
  CHECK_EVAL(a,
             "(let ((p (open-input-string \"[1]x\")))"
             "  (json-read p) (read-char p))",
             SCHEME_RESULT_OK, "#\\x\n");
  /* Long strings come in pieces. */
  CHECK_EVAL(a,
             "(let ((s (make-string 20000 #\\x3bb)))"
             "  (equal? s (r (string-append \"\\\"\" s \"\\\"\"))))",
             SCHEME_RESULT_OK, "#t\n");
  CHECK_EVAL(a, "(string-length (r (w (make-string 9000 #\\\"))))",
             SCHEME_RESULT_OK, "9000\n");
  /* Deep nesting needs no recursion. */
  CHECK_EVAL(a,
             "(let ((v (r (string-append (make-string 100000 #\\[)"
             "                           (make-string 100000 #\\])))))"
             "  (let loop ((v v) (n 0))"
             "    (if (= (vector-length v) 0) n"
             "        (loop (vector-ref v 0) (+ n 1)))))",
             SCHEME_RESULT_OK, "99999\n");
}

static void test_errors(scheme_instance *a) {
  static const char *const BAD[] = {
      "[1,]",
      "[1 2]",
      "{\\\"a\\\" 1}",
      "{1:2}",
      "{\\\"a\\\":}",
      "[",
      "]",
      "01",
      "1.",
      "1e",
      "-",
      ".5",
      "+1",
      "tru",
      "nul",
      "[true,",
      "\\\"ab",
      "\\\"\\\\x\\\"",
      "\\\"\\\\u12\\\"",
      "{,}",
      "[}",
      "{]",
      "\\\"\\\\ud800\\\"",
      "\\\"\\\\udc00x\\\"",
      "\\\"\\\\ud800\\\\u0041\\\"",
  };
  for (size_t k = 0; k < sizeof(BAD) / sizeof(*BAD); k++) {
    char program[128];
    snprintf(program, sizeof(program), "(reason (lambda () (r \"%s\")))",
             BAD[k]);
    CHECK_EVAL_HAS(a, program, SCHEME_RESULT_OK, "\"json: ");
  }
  CHECK_EVAL(a, "(reason (lambda () (r \"[1 2]\")))", SCHEME_RESULT_OK,
             "\"json: unexpected character at character 4\"\n");
  CHECK_EVAL(a, "(reason (lambda () (r \"\\\"a\\tb\\\"\")))", SCHEME_RESULT_OK,
             "\"json: control character in a string at character 3\"\n");
  CHECK_EVAL(a, "(reason (lambda () (r \"[1,\")))", SCHEME_RESULT_OK,
             "\"json: unexpected end of input at character 4\"\n");
  CHECK_EVAL(a,
             "(guard (e ((error-object? e) (error-object? e)))"
             "  (r \"[\"))",
             SCHEME_RESULT_OK, "#t\n");
  CHECK_EVAL(a, "(json-error? (make-parameter 1))", SCHEME_RESULT_OK, "#f\n");
  CHECK_EVAL(a, "(guard (e (#t (json-error? e))) (error \"x\"))",
             SCHEME_RESULT_OK, "#f\n");
  CHECK_EVAL_HAS(a, "(json-read 5)", SCHEME_RESULT_ERROR,
                 "wrong type of argument 5");
  CHECK_EVAL_HAS(a, "(json-read (open-output-string))", SCHEME_RESULT_ERROR,
                 "json: cannot read from the port");
  /* A generator that failed fails again. */
  CHECK_EVAL(a,
             "(let ((g (json-generator (open-input-string \"[x]\"))))"
             "  (g) (list (reason g) (reason g)))",
             SCHEME_RESULT_OK,
             "(\"json: unexpected character at character 2\" "
             "\"json: the text failed before\")\n");
}

static void test_limits(scheme_instance *a) {
  CHECK_EVAL(a,
             "(parameterize ((json-nesting-depth-limit 2))"
             "  (list (r \"[[1]]\") (reason (lambda () (r \"[[[1]]]\")))))",
             SCHEME_RESULT_OK, "(#(#(1)) \"json: nested too deeply\")\n");
  CHECK_EVAL(a,
             "(parameterize ((json-nesting-depth-limit 0))"
             "  (list (r \"1\") (reason (lambda () (r \"[]\")))))",
             SCHEME_RESULT_OK, "(1 \"json: nested too deeply\")\n");
  CHECK_EVAL(a,
             "(parameterize ((json-number-of-character-limit 5))"
             "  (list (r \"[1,2]\") (reason (lambda () (r \"[1,22]\")))))",
             SCHEME_RESULT_OK, "(#(1 2) \"json: too many characters\")\n");
  CHECK_EVAL(a,
             "(parameterize ((json-number-of-character-limit 2.5))"
             "  (reason (lambda () (r \"123\"))))",
             SCHEME_RESULT_OK, "\"json: too many characters\"\n");
  CHECK_EVAL(a,
             "(parameterize ((json-nesting-depth-limit -1))"
             "  (reason (lambda () (r \"1\"))))",
             SCHEME_RESULT_OK,
             "\"json: a limit must be a real number >= 0\"\n");
  CHECK_EVAL(a,
             "(parameterize ((json-nesting-depth-limit (expt 10 30)))"
             "  (r \"[[]]\"))",
             SCHEME_RESULT_OK, "#(#())\n");
}

static void test_generator(scheme_instance *a) {
  CHECK_EVAL(a, "(tokens \"{\\\"a\\\":[1,\\\"b\\\",null,false]}\")",
             SCHEME_RESULT_OK,
             "(object-start \"a\" array-start 1 \"b\" null #f array-end "
             "object-end)\n");
  CHECK_EVAL(a, "(tokens \"42 101 1337\")", SCHEME_RESULT_OK, "(42)\n");
  CHECK_EVAL(a, "(tokens \"[42] 101 1337\")", SCHEME_RESULT_OK,
             "(array-start 42 array-end)\n");
  /* Characters from a generator. */
  CHECK_EVAL(a, "(json-read (chars \"{\\\"a\\\":[1.5,\\\"\\\\u00e9\\\"]}\"))",
             SCHEME_RESULT_OK, "((a . #(1.5 \"\xc3\xa9\")))\n");
  CHECK_EVAL(a, "(json-read (chars \"7\"))", SCHEME_RESULT_OK, "7\n");
  CHECK_EVAL(a, "(json-read (chars \"\"))", SCHEME_RESULT_OK, "#<eof>\n");
  CHECK_EVAL(a, "(reason (lambda () (json-read (lambda () 5))))",
             SCHEME_RESULT_OK, "\"json: the generator gave no character\"\n");
  CHECK_EVAL(a,
             "(json-fold (lambda (obj seed) (cons obj seed))"
             "  (lambda (seed) '()) (lambda (seed) (reverse seed))"
             "  (lambda (seed) '()) (lambda (seed) (cons 'obj (reverse seed)))"
             "  'top (open-input-string \"[1,{\\\"k\\\":2},3]\"))",
             SCHEME_RESULT_OK, "((1 (obj \"k\" 2) 3) . top)\n");
  CHECK_EVAL(a, "(json-fold cons #f #f #f #f 'seed (open-input-string \"\"))",
             SCHEME_RESULT_OK, "seed\n");
}

static void test_lines_and_sequences(scheme_instance *a) {
  CHECK_EVAL(a,
             "(all (json-lines-read (open-input-string"
             "  \"{\\\"a\\\":1}\\n[2]\\n3\\n\\n\\\"x\\\"\")))",
             SCHEME_RESULT_OK, "(((a . 1)) #(2) 3 \"x\")\n");
  CHECK_EVAL(a, "(all (json-lines-read (chars \"1\\n2\\n[3]\")))",
             SCHEME_RESULT_OK, "(1 2 #(3))\n");
  CHECK_EVAL(a,
             "(all (json-sequence-read (open-input-string (string"
             "  #\\x1e #\\1 #\\newline #\\x1e #\\[ #\\2 #\\newline"
             "  #\\x1e #\\3 #\\x1e #\\\" #\\a #\\\" #\\x1e #\\{ #\\}))))",
             SCHEME_RESULT_OK, "(1 \"a\" ())\n");
  CHECK_EVAL(a,
             "(all (json-sequence-read (chars (string"
             "  #\\x #\\x1e #\\t #\\r #\\u #\\e #\\newline #\\x1e #\\4"
             "  #\\space #\\5 #\\newline))))",
             SCHEME_RESULT_OK, "(#t)\n");
  CHECK_EVAL(a,
             "(parameterize ((json-number-of-character-limit 3))"
             "  (reason (lambda () (all (json-sequence-read"
             "    (open-input-string (string #\\x1e #\\[ #\\1 #\\, #\\2"
             "                                #\\]))))))) ",
             SCHEME_RESULT_OK, "\"json: too many characters\"\n");
}

static void test_write(scheme_instance *a) {
  CHECK_EVAL(a,
             "(w '((a . #(1 2.5 \"x\" null #t #f)) (|b c| . ())"
             "     (d . #())))",
             SCHEME_RESULT_OK,
             "\"{\\\"a\\\":[1,2.5,\\\"x\\\",null,true,false],"
             "\\\"b c\\\":{},\\\"d\\\":[]}\"\n");
  CHECK_EVAL(a, "(w (string #\\\" #\\\\ #\\x1 #\\newline #\\tab #\\x3bb))",
             SCHEME_RESULT_OK,
             "\"\\\"\\\\\\\"\\\\\\\\\\\\u0001\\\\n\\\\t\xce\xbb\\\"\"\n");
  /* Written in parts, which never split a character. */
  CHECK_EVAL(a,
             "(let ((s (make-string 3000 #\\x3bb)))"
             "  (equal? s (r (w s))))",
             SCHEME_RESULT_OK, "#t\n");
  CHECK_EVAL(a, "(w (expt 10 25))", SCHEME_RESULT_OK,
             "\"10000000000000000000000000\"\n");
  CHECK_EVAL(a, "(w -0.0)", SCHEME_RESULT_OK, "\"-0.0\"\n");
  CHECK_EVAL(a, "(rw \" { \\\"a\\\" : [ 1 , 2 ] } \")", SCHEME_RESULT_OK,
             "\"{\\\"a\\\":[1,2]}\"\n");
  static const char *const BAD[] = {
      "1/2",          "+inf.0",   "+nan.0",
      "1+2i",         "'sym",     "#\\a",
      "'((1 . 2))",   "'(a . 1)", "(vector 1 (list 'x))",
      "'((a . (b)))", "car",
  };
  for (size_t k = 0; k < sizeof(BAD) / sizeof(*BAD); k++) {
    char program[128];
    snprintf(program, sizeof(program), "(reason (lambda () (w %s)))", BAD[k]);
    CHECK_EVAL(a, program, SCHEME_RESULT_OK, "\"json: not a JSON value\"\n");
  }
  /* Nothing is written of a value that is not valid. */
  CHECK_EVAL(a,
             "(let ((out (open-output-string)))"
             "  (reason (lambda () (json-write (vector 1 2 'x) out)))"
             "  (get-output-string out))",
             SCHEME_RESULT_OK, "\"\"\n");
  CHECK_EVAL(a,
             "(let ((v (make-vector 1 '())))"
             "  (let loop ((k 0) (v v))"
             "    (if (< k 100000)"
             "        (let ((inner (vector '()))) (vector-set! v 0 inner)"
             "             (loop (+ k 1) inner))))"
             "  (string-length (w v)))",
             SCHEME_RESULT_OK, "200004\n");
  CHECK_EVAL(a,
             "(parameterize ((current-output-port (open-output-string)))"
             "  (json-write #(1)) (get-output-string (current-output-port)))",
             SCHEME_RESULT_OK, "\"[1]\"\n");
}

static void test_accumulator(scheme_instance *a) {
  CHECK_EVAL(a,
             "(let* ((parts '())"
             "       (acc (json-accumulator"
             "              (lambda (s) (set! parts (cons s parts))))))"
             "  (for-each acc '(object-start \"k\" array-start 1 null"
             "                  \"v\" array-end object-end))"
             "  (apply string-append (reverse parts)))",
             SCHEME_RESULT_OK, "\"{\\\"k\\\":[1,null,\\\"v\\\"]}\"\n");
  CHECK_EVAL(a,
             "(let ((out (open-output-string)))"
             "  (json-write '((a . \"x\")) (lambda (s) (write-string s out)))"
             "  (get-output-string out))",
             SCHEME_RESULT_OK, "\"{\\\"a\\\":\\\"x\\\"}\"\n");
  static const char *const BAD[] = {
      "'(array-end)",
      "'(object-start 1)",
      "'(object-start \"k\" object-end)",
      "'(array-start object-end)",
      "'(1 2)",
      "'(array-start x)",
      "'(object-start array-start)",
      "(list 'array-start (/ 1 3))",
  };
  for (size_t k = 0; k < sizeof(BAD) / sizeof(*BAD); k++) {
    char program[160];
    snprintf(program, sizeof(program),
             "(reason (lambda () (for-each (json-accumulator"
             " (open-output-string)) %s)))",
             BAD[k]);
    CHECK_EVAL_HAS(a, program, SCHEME_RESULT_OK, "\"json: ");
  }
}

/* The limits of the instance hold for what the module does. */
static void test_instance_limits(void) {
  scheme_config config = {.step_limit = 100000};
  scheme_instance *a = with_json(&config);
  CHECK_EVAL_HAS(a,
                 "(r (string-append \"\\\"\" (make-string 200000 #\\a)"
                 "                  \"\\\"\"))",
                 SCHEME_RESULT_STEP_LIMIT, "");
  CHECK_EVAL(a, "(r \"[1]\")", SCHEME_RESULT_OK, "#(1)\n");
  scheme_instance_free(a);

  scheme_config small = {.memory_limit = 4 << 20};
  scheme_instance *b = with_json(&small);
  CHECK_EVAL_HAS(b,
                 "(let ((s (make-string 100000 #\\a)))"
                 "  (let loop ((l '()))"
                 "    (loop (cons (r (string-append \"\\\"\" s \"\\\"\"))"
                 "                l))))",
                 SCHEME_RESULT_OUT_OF_MEMORY, "");
  CHECK_EVAL(b, "(r \"[1]\")", SCHEME_RESULT_OK, "#(1)\n");
  scheme_instance_free(b);
}

/*
 * Runs a program with a collection at every allocation, which moves every
 * object that handles hold, and checks what it printed.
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
  CHECK(scheme__modules_add(m, scheme_json(), &message) == SCHEME_OK);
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
      "(import (scheme base) (scheme write) (srfi 180))"
      "(define text (string-append \"{\\\"a\\\":[1,2.5,\\\"\""
      "  (make-string 5000 #\\x3bb) \"\\\",null,{\\\"b\\\":[]}],"
      "\\\"c\\\":true}\"))"
      "(define v (json-read (open-input-string text)))"
      "(define out (open-output-string))"
      "(json-write v out)"
      "(write (string=? text (get-output-string out)))"
      "(write (json-read (let ((p (open-input-string \"[1,{\\\"x\\\":2}]\")))"
      "  (lambda () (read-char p)))))",
      "#t#(1 ((x . 2)))");
}

/* (json) is (srfi 180) under another name. */
static void test_alias(void) {
  scheme_instance *a = with_json(NULL);
  CHECK_EVAL(a,
             "(import (prefix (json) j:))"
             "(list (eq? j:json-read json-read) (eq? j:json-write json-write)"
             "      (j:json-read (open-input-string \"[1]\")))",
             SCHEME_RESULT_OK, "(#t #t #(1))\n");
  scheme_instance_free(a);
}

int main(void) {
  test_alias();
  scheme_instance *a = with_json(NULL);
  test_read(a);
  test_errors(a);
  test_limits(a);
  test_generator(a);
  test_lines_and_sequences(a);
  test_write(a);
  test_accumulator(a);
  scheme_instance_free(a);
  test_instance_limits();
  test_stress();
  return CHECK_DONE();
}
