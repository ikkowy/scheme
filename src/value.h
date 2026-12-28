/*
 * Representation of Scheme values.
 *
 * A value is one machine word. Code outside this header must not depend on
 * its bit layout. Names starting with scheme__ or SCHEME__ are internal to
 * the interpreter's value and memory management.
 */

#ifndef SCHEME_VALUE_H
#define SCHEME_VALUE_H

#include "unicode.h"

#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

typedef uintptr_t scheme_value;

/** Outcome of an operation that can fail for more than one reason. */
typedef enum {
  SCHEME_OK,
  SCHEME_ERROR_OUT_OF_MEMORY,
  SCHEME_ERROR_WRONG_TYPE,
  /* The argument has the right type but an unacceptable value. */
  SCHEME_ERROR_OUT_OF_RANGE,
  SCHEME_ERROR_DIVISION_BY_ZERO,
  /* The result exists but is beyond what this implementation supports. */
  SCHEME_ERROR_RESTRICTION,
  /* A file could not be opened. */
  SCHEME_ERROR_FILE,
  /* Reading from or writing to a port failed. */
  SCHEME_ERROR_IO,
  SCHEME_ERROR_CLOSED_PORT,
  /* The input does not follow the syntax of data. */
  SCHEME_ERROR_READ,
  /* The object must not be modified, such as a literal constant. */
  SCHEME_ERROR_IMMUTABLE,
  /* A form does not follow the syntax of expressions and definitions. */
  SCHEME_ERROR_SYNTAX,
  /* An object was raised and no exception handler took it. */
  SCHEME_ERROR_UNCAUGHT,
  /* The program took more steps than allowed. */
  SCHEME_ERROR_STEP_LIMIT,
  /* The program ran past its deadline. */
  SCHEME_ERROR_TIMEOUT,
  /* The host asked the program to stop. */
  SCHEME_ERROR_INTERRUPTED,
  /* The program wrote more output than allowed. */
  SCHEME_ERROR_OUTPUT_LIMIT,
  /* The program asked to end, with exit or emergency-exit. */
  SCHEME_EXIT
} scheme_status;

/**
 * Whether a failure ends the evaluation instead of being raised as an error
 * that the program may handle: exhausted memory and limits.
 */
static inline bool scheme__is_fatal(scheme_status s) {
  return s == SCHEME_ERROR_OUT_OF_MEMORY || s == SCHEME_ERROR_STEP_LIMIT ||
         s == SCHEME_ERROR_TIMEOUT || s == SCHEME_ERROR_INTERRUPTED ||
         s == SCHEME_ERROR_OUTPUT_LIMIT;
}

typedef struct scheme_gc scheme_gc;

/*
 * Bit layout. The low bits select the kind of value:
 *
 *   ...xxxx1  fixnum, the remaining bits hold the integer
 *   ...x000   pointer to a heap object, which is aligned to 8 bytes
 *   ...x010   immediate; bits 3-7 hold its kind, the bits above its payload
 *   ...x100   flonum, on 64-bit machines only
 *
 * The tag 110 is unused.
 *
 * A flonum is a double whose sign moved to the lowest bit and whose
 * exponent lost its top three bits, which leaves the 61 bits above the tag.
 * That holds zeros and every double of a magnitude from 2^-126 up to below
 * 2^129. Other doubles, such as infinities, NaNs and subnormal numbers, are
 * heap objects.
 */
enum {
  SCHEME__TAG_BITS = 3,
  SCHEME__TAG_IMMEDIATE = 2,
  SCHEME__TAG_FLONUM = 4,
  SCHEME__KIND_BITS = 5,
  SCHEME__PAYLOAD_SHIFT = SCHEME__TAG_BITS + SCHEME__KIND_BITS
};

enum { SCHEME__KIND_CHAR, SCHEME__KIND_CONSTANT };

enum {
  SCHEME__CONSTANT_FALSE,
  SCHEME__CONSTANT_TRUE,
  SCHEME__CONSTANT_EMPTY_LIST,
  SCHEME__CONSTANT_EOF,
  SCHEME__CONSTANT_UNSPECIFIED,
  SCHEME__CONSTANT_UNASSIGNED
};

typedef enum {
  SCHEME_TYPE_FIXNUM,
  SCHEME_TYPE_CHAR,
  SCHEME_TYPE_BOOLEAN,
  SCHEME_TYPE_EMPTY_LIST,
  SCHEME_TYPE_EOF,
  SCHEME_TYPE_UNSPECIFIED,
  /* Internal: the content of a variable that has no value yet. */
  SCHEME_TYPE_UNASSIGNED,
  SCHEME_TYPE_PAIR,
  SCHEME_TYPE_STRING,
  SCHEME_TYPE_SYMBOL,
  SCHEME_TYPE_VECTOR,
  SCHEME_TYPE_BYTEVECTOR,
  SCHEME_TYPE_BIGNUM,
  SCHEME_TYPE_RATNUM,
  SCHEME_TYPE_FLONUM,
  SCHEME_TYPE_COMPNUM,
  SCHEME_TYPE_PORT,
  SCHEME_TYPE_CLOSURE,
  SCHEME_TYPE_PRIMITIVE,
  SCHEME_TYPE_CONTINUATION,
  SCHEME_TYPE_VALUES,
  SCHEME_TYPE_ERROR_OBJECT,
  SCHEME_TYPE_ENVIRONMENT,
  SCHEME_TYPE_RECORD_TYPE,
  SCHEME_TYPE_RECORD,
  /* An object of a type that a module defined. */
  SCHEME_TYPE_FOREIGN,
  /* Internal objects of the compiler and the virtual machine. */
  SCHEME_TYPE_CODE,
  SCHEME_TYPE_BOX,
  SCHEME_TYPE_CELL,
  SCHEME_TYPE_IDENTIFIER,
  SCHEME_TYPE_MACRO
} scheme_type;

/* Header of every heap object. */
typedef struct scheme__object {
  uint8_t type; /* scheme_type */
  bool immutable;
  bool old;        /* survived a collection or never moves */
  bool remembered; /* may refer to young objects */
  bool marked;
  uint8_t gc;    /* flags of the collector */
  uint16_t size; /* bytes the collector copies */
} scheme__object;

typedef struct {
  scheme__object header;
  scheme_value car;
  scheme_value cdr;
} scheme__pair;

#define SCHEME_FIXNUM_MAX (INTPTR_MAX / 2)
#define SCHEME_FIXNUM_MIN (-SCHEME_FIXNUM_MAX - 1)

static inline scheme_value scheme__make_immediate(uintptr_t kind,
                                                  uintptr_t payload) {
  return payload << SCHEME__PAYLOAD_SHIFT | kind << SCHEME__TAG_BITS |
         SCHEME__TAG_IMMEDIATE;
}

static inline bool scheme__is_immediate_kind(scheme_value v, uintptr_t kind) {
  uintptr_t mask = ((uintptr_t)1 << SCHEME__PAYLOAD_SHIFT) - 1;
  return (v & mask) == (kind << SCHEME__TAG_BITS | SCHEME__TAG_IMMEDIATE);
}

#if UINTPTR_MAX == UINT64_MAX
#define SCHEME__IMMEDIATE_FLONUMS 1
/* Biases the exponent so that the immediate range starts at zero. */
#define SCHEME__FLONUM_BIAS ((uint64_t)896 << 53)
#else
#define SCHEME__IMMEDIATE_FLONUMS 0
#endif

static inline bool scheme__is_immediate_flonum(scheme_value v) {
  return (v & ((1u << SCHEME__TAG_BITS) - 1)) == SCHEME__TAG_FLONUM;
}

/** Encodes d as an immediate value if it has one. */
static inline bool scheme__encode_flonum(double d, scheme_value *out) {
#if SCHEME__IMMEDIATE_FLONUMS
  uint64_t bits;
  memcpy(&bits, &d, sizeof(bits));
  uint64_t r = bits << 1 | bits >> 63;
  if (r > 1) {
    /* Exponents out of range wrap around or leave the top bits set. */
    r -= SCHEME__FLONUM_BIAS;
    if (r >> 53 == 0 || r >> 61 != 0)
      return false;
  }
  *out = (scheme_value)(r << SCHEME__TAG_BITS | SCHEME__TAG_FLONUM);
  return true;
#else
  (void)d;
  (void)out;
  return false;
#endif
}

/** v must be an immediate flonum. */
static inline double scheme__decode_flonum(scheme_value v) {
  assert(scheme__is_immediate_flonum(v));
  uint64_t r = (uint64_t)v >> SCHEME__TAG_BITS;
#if SCHEME__IMMEDIATE_FLONUMS
  if (r > 1)
    r += SCHEME__FLONUM_BIAS;
#endif
  uint64_t bits = r >> 1 | r << 63;
  double d;
  memcpy(&d, &bits, sizeof(d));
  return d;
}

static inline bool scheme__is_object(scheme_value v) {
  uintptr_t mask = ((uintptr_t)1 << SCHEME__TAG_BITS) - 1;
  return (v & mask) == 0;
}

static inline scheme__object *scheme__object_of(scheme_value v) {
  assert(scheme__is_object(v));
  return (scheme__object *)v;
}

static inline scheme_value scheme__value_of(const scheme__object *obj) {
  return (uintptr_t)obj;
}

/** Records that the old object obj may now refer to young objects. */
void scheme__gc_remember(scheme_gc *gc, scheme__object *obj);

/*
 * The start of struct scheme_gc, for inline functions. New objects are
 * carved from [bump, limit); the collector sets limit to bump when an
 * allocation must take the slow path.
 */
typedef struct {
  struct scheme__gc_root *roots;
  uint8_t *bump;
  uint8_t *limit;
  size_t bumped; /* objects carved since the collector last looked */
  bool color;    /* the mark that new objects get */
} scheme__gc_head;

/**
 * Carves a young object of size bytes, a multiple of 8 and at least 16, from
 * the nursery, or returns NULL. The type must be one that moves and owns no
 * buffers, such as a pair.
 */
static inline scheme__object *scheme__gc_bump(scheme_gc *gc, scheme_type type,
                                              size_t size) {
  scheme__gc_head *head = (scheme__gc_head *)gc;
  assert(size % 8 == 0 && size >= 16 && size <= UINT16_MAX);
  if ((size_t)(head->limit - head->bump) < size)
    return NULL;
  scheme__object *obj = (scheme__object *)head->bump;
  head->bump += size;
  head->bumped++;
  obj->type = (uint8_t)type;
  obj->immutable = false;
  obj->old = false;
  obj->remembered = false;
  obj->marked = head->color;
  obj->gc = 0;
  obj->size = (uint16_t)size;
  return obj;
}

/** Must follow every store of v into a field of obj after its creation. */
static inline void scheme__gc_write_barrier(scheme_gc *gc, scheme__object *obj,
                                            scheme_value v) {
  if (obj->old && !obj->remembered && scheme__is_object(v) &&
      !scheme__object_of(v)->old)
    scheme__gc_remember(gc, obj);
}

/** Corresponds to eq? in Scheme. */
static inline bool scheme_is_eq(scheme_value a, scheme_value b) {
  return a == b;
}

static inline bool scheme_is_in_fixnum_range(intptr_t n) {
  return n >= SCHEME_FIXNUM_MIN && n <= SCHEME_FIXNUM_MAX;
}

static inline bool scheme_is_fixnum(scheme_value v) { return (v & 1) != 0; }

/** n must be in fixnum range. */
static inline scheme_value scheme_make_fixnum(intptr_t n) {
  assert(scheme_is_in_fixnum_range(n));
  return (uintptr_t)n << 1 | 1;
}

static inline intptr_t scheme_fixnum_value(scheme_value v) {
  assert(scheme_is_fixnum(v));
  /* Sign extension without relying on the behavior of signed shifts. */
  uintptr_t sign = (uintptr_t)SCHEME_FIXNUM_MAX + 1;
  uintptr_t u = v >> 1;
  return (intptr_t)(u ^ sign) - (intptr_t)sign;
}

static inline bool scheme_is_char(scheme_value v) {
  return scheme__is_immediate_kind(v, SCHEME__KIND_CHAR);
}

/** cp must be a Unicode scalar value. */
static inline scheme_value scheme_make_char(unicode_codepoint cp) {
  assert(unicode_is_scalar(cp));
  return scheme__make_immediate(SCHEME__KIND_CHAR, cp);
}

static inline unicode_codepoint scheme_char_value(scheme_value v) {
  assert(scheme_is_char(v));
  return (unicode_codepoint)(v >> SCHEME__PAYLOAD_SHIFT);
}

static inline scheme_value scheme_false(void) {
  return scheme__make_immediate(SCHEME__KIND_CONSTANT, SCHEME__CONSTANT_FALSE);
}

static inline scheme_value scheme_true(void) {
  return scheme__make_immediate(SCHEME__KIND_CONSTANT, SCHEME__CONSTANT_TRUE);
}

static inline scheme_value scheme_empty_list(void) {
  return scheme__make_immediate(SCHEME__KIND_CONSTANT,
                                SCHEME__CONSTANT_EMPTY_LIST);
}

static inline scheme_value scheme_eof(void) {
  return scheme__make_immediate(SCHEME__KIND_CONSTANT, SCHEME__CONSTANT_EOF);
}

/** The value of expressions whose value the standard leaves unspecified. */
static inline scheme_value scheme_unspecified(void) {
  return scheme__make_immediate(SCHEME__KIND_CONSTANT,
                                SCHEME__CONSTANT_UNSPECIFIED);
}

/** Internal: marks a variable that has no value yet. */
static inline scheme_value scheme__unassigned(void) {
  return scheme__make_immediate(SCHEME__KIND_CONSTANT,
                                SCHEME__CONSTANT_UNASSIGNED);
}

static inline bool scheme__is_unassigned(scheme_value v) {
  return scheme_is_eq(v, scheme__unassigned());
}

static inline scheme_value scheme_make_boolean(bool b) {
  return b ? scheme_true() : scheme_false();
}

static inline bool scheme_is_boolean(scheme_value v) {
  return scheme_is_eq(v, scheme_false()) || scheme_is_eq(v, scheme_true());
}

/** Only #f counts as false in conditionals; everything else is true. */
static inline bool scheme_is_false(scheme_value v) {
  return scheme_is_eq(v, scheme_false());
}

static inline bool scheme_is_empty_list(scheme_value v) {
  return scheme_is_eq(v, scheme_empty_list());
}

static inline bool scheme_is_eof(scheme_value v) {
  return scheme_is_eq(v, scheme_eof());
}

static inline bool scheme_is_unspecified(scheme_value v) {
  return scheme_is_eq(v, scheme_unspecified());
}

static inline scheme_type scheme_type_of(scheme_value v) {
  if (scheme__is_object(v))
    return (scheme_type)scheme__object_of(v)->type;
  if (scheme_is_fixnum(v))
    return SCHEME_TYPE_FIXNUM;
  if (scheme__is_immediate_flonum(v))
    return SCHEME_TYPE_FLONUM;
  if (scheme_is_char(v))
    return SCHEME_TYPE_CHAR;
  assert(scheme__is_immediate_kind(v, SCHEME__KIND_CONSTANT));

  switch (v >> SCHEME__PAYLOAD_SHIFT) {
  case SCHEME__CONSTANT_FALSE:
  case SCHEME__CONSTANT_TRUE:
    return SCHEME_TYPE_BOOLEAN;
  case SCHEME__CONSTANT_EMPTY_LIST:
    return SCHEME_TYPE_EMPTY_LIST;
  case SCHEME__CONSTANT_EOF:
    return SCHEME_TYPE_EOF;
  case SCHEME__CONSTANT_UNASSIGNED:
    return SCHEME_TYPE_UNASSIGNED;
  default:
    assert(scheme_is_unspecified(v));
    return SCHEME_TYPE_UNSPECIFIED;
  }
}

/**
 * Tells whether v must not be modified. Values that no operation can modify,
 * such as fixnums, count as immutable.
 */
static inline bool scheme_is_immutable(scheme_value v) {
  return !scheme__is_object(v) || scheme__object_of(v)->immutable;
}

/** Marks a heap object, such as a literal constant, as immutable. */
static inline void scheme_set_immutable(scheme_value v) {
  scheme__object_of(v)->immutable = true;
}

static inline bool scheme_is_pair(scheme_value v) {
  return scheme__is_object(v) && scheme__object_of(v)->type == SCHEME_TYPE_PAIR;
}

/** Allocates a pair when the nursery has no room left. */
bool scheme__make_pair_slow(scheme_gc *gc, scheme_value car, scheme_value cdr,
                            scheme_value *out);

/**
 * Allocates a pair.
 *
 * @return false if memory is exhausted; *out is then unchanged.
 */
static inline bool scheme_make_pair(scheme_gc *gc, scheme_value car,
                                    scheme_value cdr, scheme_value *out) {
  scheme__pair *p =
      (scheme__pair *)scheme__gc_bump(gc, SCHEME_TYPE_PAIR, sizeof(*p));
  if (p == NULL)
    return scheme__make_pair_slow(gc, car, cdr, out);
  p->car = car;
  p->cdr = cdr;
  *out = scheme__value_of(&p->header);
  return true;
}

static inline scheme__pair *scheme__pair_of(scheme_value v) {
  assert(scheme_is_pair(v));
  return (scheme__pair *)scheme__object_of(v);
}

static inline scheme_value scheme_car(scheme_value pair) {
  return scheme__pair_of(pair)->car;
}

static inline scheme_value scheme_cdr(scheme_value pair) {
  return scheme__pair_of(pair)->cdr;
}

/**
 * The length of a proper list, false for other values, circular lists
 * included.
 */
bool scheme__list_length(scheme_value v, size_t *out);

/** pair must not be immutable. */
static inline void scheme_set_car(scheme_gc *gc, scheme_value pair,
                                  scheme_value v) {
  assert(!scheme_is_immutable(pair));
  scheme__pair_of(pair)->car = v;
  scheme__gc_write_barrier(gc, scheme__object_of(pair), v);
}

/** pair must not be immutable. */
static inline void scheme_set_cdr(scheme_gc *gc, scheme_value pair,
                                  scheme_value v) {
  assert(!scheme_is_immutable(pair));
  scheme__pair_of(pair)->cdr = v;
  scheme__gc_write_barrier(gc, scheme__object_of(pair), v);
}

#endif
