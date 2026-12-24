/*
 * Conversion between numbers and their written form, independent of the
 * C locale.
 */

#ifndef SCHEME_NUMBER_TEXT_H
#define SCHEME_NUMBER_TEXT_H

#include "number.h"

/**
 * Parses len bytes of UTF-8 text as a number in the given default radix,
 * which a prefix such as #x overrides. *out becomes the number, or #f if
 * the text is not a number. The radix must be 2, 8, 10 or 16. Exponents
 * too large to compute exactly yield SCHEME_ERROR_RESTRICTION.
 */
scheme_status scheme_number_from_utf8(scheme_gc *gc, const uint8_t *s,
                                      size_t len, int radix,
                                      scheme_value *out);

/**
 * Writes z in the given radix, which must be 2, 8, 10 or 16, and 10 for
 * inexact numbers. Inexact numbers get the fewest digits that read back
 * as the same number. *out receives a NUL-terminated buffer of *len bytes
 * that the caller frees.
 */
scheme_status scheme_number_to_ascii(scheme_gc *gc, scheme_value z, int radix,
                                     char **out, size_t *len);

#endif
