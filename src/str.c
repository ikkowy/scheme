#include "str.h"

#include <assert.h>
#include <string.h>

static unsigned width_of(unicode_codepoint cp) {
  return cp < 0x100 ? 1 : cp < 0x10000 ? 2 : 4;
}

static unicode_codepoint get(const void *data, unsigned width, size_t k) {
  switch (width) {
  case 1:
    return ((const uint8_t *)data)[k];
  case 2:
    return ((const uint16_t *)data)[k];
  default:
    return ((const uint32_t *)data)[k];
  }
}

/* cp must fit the width. */
static void put(void *data, unsigned width, size_t k, unicode_codepoint cp) {
  switch (width) {
  case 1:
    ((uint8_t *)data)[k] = (uint8_t)cp;
    break;
  case 2:
    ((uint16_t *)data)[k] = (uint16_t)cp;
    break;
  default:
    ((uint32_t *)data)[k] = cp;
    break;
  }
}

static scheme__string *string_of(scheme_value v) {
  assert(scheme_is_string(v));
  return (scheme__string *)scheme__object_of(v);
}

/*
 * Allocates a string with uninitialized characters. The buffer is allocated
 * first, so that no half-built object is ever visible to the collector.
 */
static scheme__string *allocate(scheme_gc *gc, size_t length, unsigned width) {
  void *data = NULL;
  if (length > 0) {
    if (length > SIZE_MAX / width)
      return NULL;
    data = scheme__gc_malloc(gc, length * width);
    if (data == NULL)
      return NULL;
  }
  scheme__string *s =
      (scheme__string *)scheme_gc_allocate(gc, SCHEME_TYPE_STRING, sizeof(*s));
  if (s == NULL) {
    if (data != NULL)
      scheme__gc_release(gc, data, length * width);
    return NULL;
  }
  s->width = (uint8_t)width;
  s->length = length;
  s->data = data;
  return s;
}

bool scheme_make_string(scheme_gc *gc, size_t length, unicode_codepoint fill,
                        scheme_value *out) {
  assert(unicode_is_scalar(fill));
  unsigned width = width_of(fill);
  scheme__string *s = allocate(gc, length, width);
  if (s == NULL)
    return false;
  for (size_t k = 0; k < length; k++)
    put(s->data, width, k, fill);
  *out = scheme__value_of(&s->header);
  return true;
}

bool scheme_make_string_utf8(scheme_gc *gc, const uint8_t *s, size_t len,
                             scheme_value *out) {
  assert(unicode_is_valid_utf8(s, len));
  size_t length = 0;
  unsigned width = 1;
  unicode_codepoint cp;
  for (size_t i = 0; i < len; length++) {
    i += (size_t)unicode_decode_utf8(s + i, len - i, &cp);
    if (width_of(cp) > width)
      width = width_of(cp);
  }

  scheme__string *str = allocate(gc, length, width);
  if (str == NULL)
    return false;
  size_t k = 0;
  for (size_t i = 0; i < len; k++) {
    i += (size_t)unicode_decode_utf8(s + i, len - i, &cp);
    put(str->data, width, k, cp);
  }
  *out = scheme__value_of(&str->header);
  return true;
}

bool scheme_make_string_codepoints(scheme_gc *gc, const unicode_codepoint *cps,
                                   size_t length, scheme_value *out) {
  unsigned width = 1;
  for (size_t k = 0; k < length; k++) {
    assert(unicode_is_scalar(cps[k]));
    if (width_of(cps[k]) > width)
      width = width_of(cps[k]);
  }
  scheme__string *str = allocate(gc, length, width);
  if (str == NULL)
    return false;
  for (size_t k = 0; k < length; k++)
    put(str->data, width, k, cps[k]);
  *out = scheme__value_of(&str->header);
  return true;
}

/* The smallest width that fits characters [start, start + n) of str. */
static unsigned range_width(const scheme__string *str, size_t start, size_t n) {
  unsigned width = 1;
  for (size_t k = 0; k < n && width < str->width; k++) {
    unsigned w = width_of(get(str->data, str->width, start + k));
    if (w > width)
      width = w;
  }
  return width;
}

/* Copies n characters of src from start into dst at index at. */
static void copy_chars(scheme__string *dst, size_t at,
                       const scheme__string *src, size_t start, size_t n) {
  if (n == 0)
    return;
  if (dst->width == src->width) {
    memcpy((uint8_t *)dst->data + at * dst->width,
           (const uint8_t *)src->data + start * src->width, n * src->width);
    return;
  }
  for (size_t k = 0; k < n; k++)
    put(dst->data, dst->width, at + k, get(src->data, src->width, start + k));
}

bool scheme_substring(scheme_gc *gc, scheme_value s, size_t start, size_t end,
                      scheme_value *out) {
  assert(start <= end && end <= scheme_string_length(s));
  size_t n = end - start;
  unsigned width = range_width(string_of(s), start, n);
  SCHEME_GC_PROTECT(gc, s);
  scheme__string *str = allocate(gc, n, width);
  SCHEME_GC_UNPROTECT(gc, s);
  if (str == NULL)
    return false;
  copy_chars(str, 0, string_of(s), start, n);
  *out = scheme__value_of(&str->header);
  return true;
}

bool scheme__string_append(scheme_gc *gc, const scheme_value *strings,
                           size_t count, scheme_value *out) {
  size_t total = 0;
  unsigned width = 1;
  for (size_t k = 0; k < count; k++) {
    const scheme__string *str = string_of(strings[k]);
    if (str->length > SIZE_MAX - total)
      return false;
    total += str->length;
    unsigned w = range_width(str, 0, str->length);
    if (w > width)
      width = w;
  }
  scheme__string *result = allocate(gc, total, width);
  if (result == NULL)
    return false;
  size_t at = 0;
  for (size_t k = 0; k < count; k++) {
    const scheme__string *str = string_of(strings[k]);
    copy_chars(result, at, str, 0, str->length);
    at += str->length;
  }
  *out = scheme__value_of(&result->header);
  return true;
}

/* Converts the characters to a larger width; *s may move. */
static bool widen(scheme_gc *gc, scheme_value *s, unsigned width) {
  scheme_value v = *s;
  size_t length = string_of(v)->length;
  SCHEME_GC_PROTECT(gc, v);
  void *data = NULL;
  if (length <= SIZE_MAX / width)
    data = scheme__gc_malloc(gc, length * width);
  SCHEME_GC_UNPROTECT(gc, v);
  *s = v;
  if (data == NULL)
    return false;

  scheme__string *str = string_of(v);
  for (size_t k = 0; k < str->length; k++)
    put(data, width, k, get(str->data, str->width, k));
  scheme__gc_release(gc, str->data, str->length * str->width);
  str->data = data;
  str->width = (uint8_t)width;
  return true;
}

bool scheme_string_set(scheme_gc *gc, scheme_value s, size_t k,
                       unicode_codepoint cp) {
  scheme__string *str = string_of(s);
  assert(!scheme_is_immutable(s));
  assert(k < str->length);
  assert(unicode_is_scalar(cp));

  if (width_of(cp) > str->width) {
    if (!widen(gc, &s, width_of(cp)))
      return false;
    str = string_of(s);
  }
  put(str->data, str->width, k, cp);
  return true;
}

size_t scheme_string_utf8_length(scheme_value s) {
  const scheme__string *str = string_of(s);
  size_t len = 0;
  for (size_t k = 0; k < str->length; k++) {
    unicode_codepoint cp = get(str->data, str->width, k);
    len += cp < 0x80 ? 1 : cp < 0x800 ? 2 : cp < 0x10000 ? 3 : 4;
  }
  return len;
}

void scheme_string_to_utf8(scheme_value s, uint8_t *dst) {
  const scheme__string *str = string_of(s);
  for (size_t k = 0; k < str->length; k++) {
    int n = unicode_encode_utf8(get(str->data, str->width, k), dst);
    assert(n > 0);
    dst += n;
  }
}

unsigned scheme__string_width(scheme_value s) { return string_of(s)->width; }
