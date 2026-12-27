#include "report.h"

#include "error_object.h"
#include "printer.h"
#include "symbol.h"
#include "vector.h"
#include "vm.h"

#include <stdio.h>
#include <string.h>

scheme_status scheme__report_position(scheme_gc *gc, scheme_value port,
                                      scheme_lexer_position p) {
  if (p.line == 0)
    return SCHEME_OK;
  char text[64];
  int n = snprintf(text, sizeof(text), "%zu:%zu: ", p.line, p.column);
  return scheme_write_utf8(gc, port, (const uint8_t *)text, (size_t)n);
}

scheme_status scheme__report_text(scheme_gc *gc, scheme_value port,
                                  const char *text) {
  return scheme_write_utf8(gc, port, (const uint8_t *)text, strlen(text));
}

/*
 * Writes "file:line:column: ", without the file if it is #f or main, or
 * nothing if the line is 0. The file is a symbol, which never moves.
 */
static scheme_status report_place(scheme_gc *gc, scheme_value port,
                                  scheme_value file, scheme_lexer_position p,
                                  const char *main) {
  if (p.line == 0)
    return SCHEME_OK;
  scheme_status s = SCHEME_OK;
  if (scheme_is_symbol(file)) {
    size_t len;
    const uint8_t *name = scheme_symbol_name_utf8(file, &len);
    if (main == NULL || strlen(main) != len || memcmp(main, name, len) != 0) {
      s = scheme_write_utf8(gc, port, name, len);
      if (s == SCHEME_OK)
        s = scheme__report_text(gc, port, ":");
    }
  }
  return s == SCHEME_OK ? scheme__report_position(gc, port, p) : s;
}

scheme_status scheme__report_syntax_error(scheme_gc *gc, scheme_value port,
                                          const scheme_syntax_error *e,
                                          const char *main) {
  scheme_value form = e->form;
  SCHEME_GC_PROTECT(gc, form);
  scheme_status s = report_place(gc, port, e->file, e->position, main);
  if (s == SCHEME_OK)
    s = scheme__report_text(gc, port, "syntax error: ");
  if (s == SCHEME_OK)
    s = scheme__report_text(gc, port, e->message);
  if (s == SCHEME_OK)
    s = scheme__report_text(gc, port, ": ");
  if (s == SCHEME_OK)
    s = scheme_write(gc, form, port, SCHEME_WRITE);
  SCHEME_GC_UNPROTECT(gc, form);
  return s;
}

scheme_status scheme__report_raised(scheme_gc *gc, scheme_value port,
                                    scheme_value obj, const char *main) {
  SCHEME_GC_PROTECT(gc, obj);
  scheme_status s;
  if (!scheme_is_error_object(obj)) {
    s = scheme__report_text(gc, port, "uncaught exception: ");
    if (s == SCHEME_OK)
      s = scheme_write(gc, obj, port, SCHEME_WRITE);
    SCHEME_GC_UNPROTECT(gc, obj);
    return s;
  }
  s = report_place(gc, port, scheme_error_object_file(obj),
                   scheme_error_object_position(obj), main);
  if (s == SCHEME_OK)
    s = scheme__report_text(gc, port, "error: ");
  if (s == SCHEME_OK)
    s = scheme_write(gc, scheme_error_object_message(obj), port,
                     SCHEME_DISPLAY);
  /* The program may have made the list circular; it ends at the cycle. */
  scheme_value l = scheme_error_object_irritants(obj), slow = l;
  SCHEME_GC_PROTECT(gc, l);
  SCHEME_GC_PROTECT(gc, slow);
  for (size_t k = 1; s == SCHEME_OK && scheme_is_pair(l); k++) {
    s = scheme__report_text(gc, port, " ");
    if (s == SCHEME_OK)
      s = scheme_write(gc, scheme_car(l), port, SCHEME_WRITE);
    l = scheme_cdr(l);
    if (k % 2 == 0) {
      slow = scheme_cdr(slow);
      if (scheme_is_eq(slow, l))
        break;
    }
  }
  SCHEME_GC_UNPROTECT(gc, slow);
  SCHEME_GC_UNPROTECT(gc, l);
  SCHEME_GC_UNPROTECT(gc, obj);
  return s;
}

/* Writes format with the decimal digits of n in place of its %zu. */
static scheme_status report_count(scheme_gc *gc, scheme_value port,
                                  const char *format, size_t n) {
  char text[64];
  int len = snprintf(text, sizeof(text), format, n);
  return scheme_write_utf8(gc, port, (const uint8_t *)text, (size_t)len);
}

scheme_status scheme__report_trace(scheme_gc *gc, scheme_value port,
                                   scheme_value trace, const char *main) {
  if (!scheme_is_vector(trace))
    return SCHEME_OK;
  enum { SLOTS = SCHEME__TRACE_SLOTS };
  size_t entries = (scheme_vector_length(trace) - 1) / SLOTS;
  size_t omitted = (size_t)scheme_fixnum_value(scheme_vector_ref(trace, 0));
  if (entries == 1 && omitted == 0 &&
      scheme_is_eq(scheme_vector_ref(trace, 1), scheme_true()) &&
      scheme_fixnum_value(scheme_vector_ref(trace, 5)) == 1)
    return SCHEME_OK;
  SCHEME_GC_PROTECT(gc, trace);
  scheme_status s = SCHEME_OK;
  /* The entries of a cycle still to come, and how often it repeats. */
  size_t cycle_left = 0, cycle_span = 0, cycle_repeats = 0;
  for (size_t k = 0; k < entries && s == SCHEME_OK; k++) {
    size_t at = 1 + SLOTS * k;
    scheme_value name = scheme_vector_ref(trace, at);
    scheme_lexer_position p = {
        (size_t)scheme_fixnum_value(scheme_vector_ref(trace, at + 2)),
        (size_t)scheme_fixnum_value(scheme_vector_ref(trace, at + 3))};
    size_t times =
        (size_t)scheme_fixnum_value(scheme_vector_ref(trace, at + 4));
    size_t span = (size_t)scheme_fixnum_value(scheme_vector_ref(trace, at + 5));
    if (span > 1) {
      cycle_left = cycle_span = span;
      cycle_repeats =
          (size_t)scheme_fixnum_value(scheme_vector_ref(trace, at + 6));
    }
    s = scheme__report_text(gc, port, "\n  ");
    if (s == SCHEME_OK)
      s = report_place(gc, port, scheme_vector_ref(trace, at + 1), p, main);
    if (s == SCHEME_OK && scheme_is_symbol(name)) {
      s = scheme__report_text(gc, port, "in ");
      if (s == SCHEME_OK)
        s = scheme_write(gc, scheme_vector_ref(trace, at), port, SCHEME_WRITE);
    } else if (s == SCHEME_OK) {
      s = scheme__report_text(
          gc, port, scheme_is_false(name) ? "in a lambda" : "at top level");
    }
    if (s == SCHEME_OK && times > 1)
      s = report_count(gc, port, ", %zu times", times);
    if (s == SCHEME_OK && cycle_left > 0 && --cycle_left == 0) {
      s = report_count(gc, port, "\n  the %zu lines above", cycle_span);
      if (s == SCHEME_OK)
        s = report_count(gc, port, ", %zu times", cycle_repeats);
    }
  }
  if (s == SCHEME_OK && omitted > 0)
    s = report_count(gc, port, "\n  and %zu more calls", omitted);
  SCHEME_GC_UNPROTECT(gc, trace);
  return s;
}

scheme_status scheme__report_result(scheme_gc *gc, scheme_value port,
                                    scheme_value result) {
  scheme_status s = SCHEME_OK;
  size_t n = scheme_vm_value_count(result);
  SCHEME_GC_PROTECT(gc, result);
  for (size_t k = 0; k < n && s == SCHEME_OK; k++) {
    scheme_value v = scheme_vm_value(result, k);
    if (n == 1 && scheme_is_unspecified(v))
      break;
    s = scheme_write(gc, v, port, SCHEME_WRITE);
    if (s == SCHEME_OK)
      s = scheme_newline(gc, port);
  }
  SCHEME_GC_UNPROTECT(gc, result);
  return s;
}
