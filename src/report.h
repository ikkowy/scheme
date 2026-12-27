/* Reports of results and errors, written as the console shows them. */

#ifndef SCHEME_REPORT_H
#define SCHEME_REPORT_H

#include "vm.h"

/** Writes "line:column: ", or nothing if the line is 0. */
scheme_status scheme__report_position(scheme_gc *gc, scheme_value port,
                                      scheme_lexer_position p);

scheme_status scheme__report_text(scheme_gc *gc, scheme_value port,
                                  const char *text);

/*
 * The positions below name their file unless it is main, the file being
 * evaluated, which may be NULL.
 */

scheme_status scheme__report_syntax_error(scheme_gc *gc, scheme_value port,
                                          const scheme_syntax_error *e,
                                          const char *main);

/** Writes an object raised and not handled, with an error's irritants. */
scheme_status scheme__report_raised(scheme_gc *gc, scheme_value port,
                                    scheme_value obj, const char *main);

/**
 * Writes the calls of a trace from scheme_vm_trace() on lines of their own,
 * each after a line break, or nothing if the trace is #f or holds only a
 * top-level form, which the position of an error tells already.
 */
scheme_status scheme__report_trace(scheme_gc *gc, scheme_value port,
                                   scheme_value trace, const char *main);

/** Writes each value of a result on a line, nothing if unspecified. */
scheme_status scheme__report_result(scheme_gc *gc, scheme_value port,
                                    scheme_value result);

#endif
