/*
 * Reads the input as JSON with the module of SRFI 180, in an instance with
 * limits, from a port and from a generator of characters, which must agree
 * on the value or on the error and where it was found. A value must read
 * back as itself from what json-write made of it, which must write the same
 * again. JSON lines and sequences of the input must agree in the same way.
 * Input that is not UTF-8 is read as Latin-1. Set SCHEME_FUZZ_SHOW to print
 * the text and how the checks ended.
 */
#include "scheme.h"
#include "srfi-180.h"
#include "unicode.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { STEPS = 2000000, MEMORY = 32 << 20, NUMBER_BITS = 1 << 16 };

static const char SETUP[] =
    "(import (scheme base) (srfi 180))"
    "(define (attempt thunk)"
    "  (guard (e ((json-error? e) (list 'error (json-error-reason e))))"
    "    (list 'ok (thunk))))"
    "(define (chars text)"
    "  (let ((port (open-input-string text))) (lambda () (read-char port))))"
    "(define (all gen)"
    "  (let loop ((acc '()))"
    "    (let ((v (gen))) (if (eof-object? v) (reverse acc)"
    "                         (loop (cons v acc))))))"
    "(define (write-text v)"
    "  (let ((out (open-output-string))) (json-write v out)"
    "    (get-output-string out)))"
    "(define (agree what a b)"
    "  (unless (equal? a b) (error \"differ:\" what a b)))"
    "(define (round-trip v)"
    "  (let ((w (attempt (lambda () (write-text v)))))"
    "    (when (eq? (car w) 'ok)"
    "      (let ((back (json-read (open-input-string (cadr w)))))"
    "        (agree 'value v back)"
    "        (agree 'text (cadr w) (write-text back))))))"
    "(define (check text)"
    "  (let ((a (attempt (lambda () (json-read (open-input-string text)))))"
    "        (b (attempt (lambda () (json-read (chars text))))))"
    "    (agree 'read a b)"
    "    (when (and (eq? (car a) 'ok) (not (eof-object? (cadr a))))"
    "      (round-trip (cadr a))))"
    "  (agree 'lines"
    "         (attempt (lambda () (all (json-lines-read"
    "                                    (open-input-string text)))))"
    "         (attempt (lambda () (all (json-lines-read (chars text))))))"
    "  (let ((a (attempt (lambda () (all (json-sequence-read"
    "                                     (open-input-string text))))))"
    "        (b (attempt (lambda () (all (json-sequence-read"
    "                                     (chars text)))))))"
    "    (agree 'sequence a b)"
    "    (when (eq? (car a) 'ok) (for-each round-trip (cadr a)))))";

static const char CHECK[] = "(check (input))";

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
  scheme_config config = {
      .memory_limit = MEMORY, .step_limit = STEPS, .number_bits = NUMBER_BITS};
  scheme_instance *instance = scheme_instance_new(&config);
  char *out;
  if (instance == NULL)
    fail("new instance", SCHEME_RESULT_OUT_OF_MEMORY, NULL);
  scheme_result r =
      scheme_instance_add_module(instance, scheme_srfi_180(), &out);
  if (r != SCHEME_RESULT_OK)
    fail("adding the module", r, out);
  if (!scheme_instance_define(instance, "input", 0, 0, input, NULL))
    fail("defining input", SCHEME_RESULT_OUT_OF_MEMORY, NULL);
  r = scheme_instance_eval(instance, SETUP, sizeof(SETUP) - 1, &out);
  if (r != SCHEME_RESULT_OK)
    fail("setup", r, out);
  free(out);
  return instance;
}

/* The input as UTF-8, read as Latin-1 if it is not UTF-8 already. */
static char *utf8_of(const uint8_t *data, size_t size, size_t *len) {
  char *out = malloc(size * 2 + 1);
  if (out == NULL)
    return NULL;
  if (unicode_is_valid_utf8(data, size)) {
    memcpy(out, data, size);
    *len = size;
    return out;
  }
  size_t n = 0;
  for (size_t k = 0; k < size; k++) {
    if (data[k] < 0x80) {
      out[n++] = (char)data[k];
    } else {
      out[n++] = (char)(0xc0 | data[k] >> 6);
      out[n++] = (char)(0x80 | (data[k] & 0x3f));
    }
  }
  *len = n;
  return out;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
  static scheme_instance *instance;
  if (instance == NULL)
    instance = make_instance();
  char *utf8 = utf8_of(data, size, &text_len);
  if (utf8 == NULL)
    return 0;
  text = utf8;
  char *out;
  scheme_result r =
      scheme_instance_eval(instance, CHECK, sizeof(CHECK) - 1, &out);
  if (getenv("SCHEME_FUZZ_SHOW") != NULL)
    fprintf(stderr, "%.*s\n-> %d: %s\n", (int)text_len, utf8, (int)r,
            out != NULL ? out : "(no text)");
  /* Limits may end a check, but nothing else may go wrong. */
  if (out == NULL || (r != SCHEME_RESULT_OK && r != SCHEME_RESULT_STEP_LIMIT &&
                      r != SCHEME_RESULT_OUT_OF_MEMORY))
    fail("check", r, out);
  free(out);
  free(utf8);
  /* The instance stays usable. */
  static const char AFTER[] = "(json-read (chars \"[1]\"))";
  r = scheme_instance_eval(instance, AFTER, sizeof(AFTER) - 1, &out);
  if (r != SCHEME_RESULT_OK || out == NULL || strcmp(out, "#(1)\n") != 0)
    fail("after the check", r, out);
  free(out);
  return 0;
}
