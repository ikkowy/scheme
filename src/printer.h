/*
 * Printer: writes the textual representation of data, without recursion.
 */

#ifndef SCHEME_PRINTER_H
#define SCHEME_PRINTER_H

#include "port.h"

typedef enum {
  /* Readable output; datum labels mark cycles only. */
  SCHEME_WRITE,
  /* Readable output; datum labels mark all shared pairs and vectors. */
  SCHEME_WRITE_SHARED,
  /*
   * Readable output without datum labels, except for cycles, which would
   * otherwise be written without end.
   */
  SCHEME_WRITE_SIMPLE,
  /* Strings and characters as they are; datum labels mark cycles. */
  SCHEME_DISPLAY
} scheme_write_style;

/**
 * Writes datum to a textual output port. May collect garbage first, which
 * moves objects other than the port and datum.
 */
scheme_status scheme_write(scheme_gc *gc, scheme_value datum, scheme_value port,
                           scheme_write_style style);

#endif
