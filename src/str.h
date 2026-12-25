/*
 * Scheme strings.
 *
 * A string has a fixed length. Its characters are stored as code points of
 * 1, 2 or 4 bytes each, the smallest width that fits every character, so
 * indexing takes constant time. Storing a wider character widens the whole
 * string.
 */

#ifndef SCHEME_STR_H
#define SCHEME_STR_H

#include "gc.h"

#include <stddef.h>
#include <stdint.h>

typedef struct {
  scheme__object header;
  uint8_t width; /* bytes per character: 1, 2 or 4 */
  size_t length; /* in characters */
  void *data;    /* NULL if the string is empty */
} scheme__string;

/** @return false if memory is exhausted; *out is then unchanged. */
bool scheme_make_string(scheme_gc *gc, size_t length, unicode_codepoint fill,
                        scheme_value *out);

/**
 * Creates a string from len bytes of valid UTF-8.
 *
 * @return false if memory is exhausted; *out is then unchanged.
 */
bool scheme_make_string_utf8(scheme_gc *gc, const uint8_t *s, size_t len,
                             scheme_value *out);

/**
 * Creates a string from length scalar values.
 *
 * @return false if memory is exhausted; *out is then unchanged.
 */
bool scheme_make_string_codepoints(scheme_gc *gc, const unicode_codepoint *cps,
                                   size_t length, scheme_value *out);

static inline bool scheme_is_string(scheme_value v) {
  return scheme__is_object(v) &&
         scheme__object_of(v)->type == SCHEME_TYPE_STRING;
}

static inline size_t scheme_string_length(scheme_value s) {
  assert(scheme_is_string(s));
  return ((const scheme__string *)scheme__object_of(s))->length;
}

/** k must be less than the length. */
static inline unicode_codepoint scheme_string_ref(scheme_value s, size_t k) {
  assert(scheme_is_string(s));
  const scheme__string *str = (const scheme__string *)scheme__object_of(s);
  assert(k < str->length);
  switch (str->width) {
  case 1:
    return ((const uint8_t *)str->data)[k];
  case 2:
    return ((const uint16_t *)str->data)[k];
  default:
    return ((const uint32_t *)str->data)[k];
  }
}

/**
 * Copies characters [start, end) of s into a new string.
 *
 * @return false if memory is exhausted; *out is then unchanged.
 */
bool scheme_substring(scheme_gc *gc, scheme_value s, size_t start, size_t end,
                      scheme_value *out);

/**
 * Concatenates count strings from an array of roots into a new string.
 *
 * @return false if memory is exhausted; *out is then unchanged.
 */
bool scheme__string_append(scheme_gc *gc, const scheme_value *strings,
                           size_t count, scheme_value *out);

/**
 * Stores cp at index k, which must be less than the length. The string must
 * not be immutable.
 *
 * @return false if the string had to be widened and memory is exhausted;
 *         the string is then unchanged.
 */
bool scheme_string_set(scheme_gc *gc, scheme_value s, size_t k,
                       unicode_codepoint cp);

size_t scheme_string_utf8_length(scheme_value s);

/** Writes scheme_string_utf8_length() bytes of UTF-8 to dst. */
void scheme_string_to_utf8(scheme_value s, uint8_t *dst);

/** Bytes per stored character, to test widening. */
unsigned scheme__string_width(scheme_value s);

#endif
