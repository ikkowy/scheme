#include "gc.h"

#include "bytevector.h"
#include "environment.h"
#include "error_object.h"
#include "foreign.h"
#include "idmap.h"
#include "number.h"
#include "port.h"
#include "procedure.h"
#include "record.h"
#include "str.h"
#include "symbol.h"
#include "syntax.h"
#include "vector.h"

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static_assert(sizeof(scheme__object) == 8, "the header takes one word");

enum {
  NURSERY_SIZE = 2 * 1024 * 1024,
  /* The nursery grows while most young objects survive, up to this. */
  MAX_NURSERY_GROWTH = 8,
  /* The heap may grow to this many nurseries before a major collection. */
  MIN_MAJOR_NURSERIES = 4,
  /* Under a limit, the nursery takes at most this part of it... */
  LIMIT_NURSERIES = 16,
  /* ...but no less than this. */
  MIN_NURSERY_SIZE = 64 * 1024,
  /* Survivor and old-space blocks. */
  BLOCK_SIZE = 256 * 1024,
  /* Larger objects are pinned rather than copied. */
  LARGE_OBJECT = 8 * 1024,
  /* Room for the header and the forwarding address. */
  MIN_OBJECT = 16,
  INITIAL_ARRAY = 64,
  /* Every this many collections of the stress mode is a major one. */
  STRESS_MAJOR_EVERY = 8,
  /* The type of an object that has been copied. */
  TYPE_FORWARD = 0xFF
};

/* Flags in the gc field of the header. */
enum {
  FLAG_PINNED = 1,
  /* Survived one minor collection. */
  FLAG_SURVIVOR = 2,
  /* Copied by the running collection but not yet scanned. */
  FLAG_FRESH = 4
};

typedef struct chunk {
  struct chunk *next;
  size_t size; /* bytes for objects */
  size_t used;
  max_align_t data[];
} chunk;

/* Objects packed into a list of chunks. */
typedef struct {
  chunk *first;
  chunk *last;
  size_t bytes;
  size_t count;
} space;

/* Where scanning a space has got to. */
typedef struct {
  chunk *c;
  size_t offset;
} cursor;

typedef struct {
  scheme__object **items;
  size_t len;
  size_t cap;
} object_array;

struct scheme_gc {
  scheme__gc_head head; /* must come first */
  space eden;
  /* Where head.bump stood when the counters last took it in. */
  uint8_t *mark;
  space survivors;
  space old;
  object_array pinned;
  /* Movable objects owning buffers, young and old. */
  object_array young_owners;
  object_array old_owners;

  size_t object_count;
  size_t allocated;
  /* Allocated since the last collection, buffers included. */
  size_t young_bytes;
  size_t nursery_size;
  size_t base_nursery_size;
  size_t major_threshold;
  size_t limit; /* on allocated, SIZE_MAX for none */

  scheme__gc_weak_map *weak_maps;
  /* Collections are put off while this is not zero. */
  unsigned inhibit;
  bool collecting;
  bool major;
  /* Children are checked for missing barriers instead of copied. */
  bool checking;
  bool check_failed;

  /* Old objects that may refer to young ones. */
  object_array remembered;
  /* An old object could not be remembered: only a major collection helps. */
  bool remembered_lost;

  /* Pinned objects marked by a major collection but not yet scanned. */
  object_array gray;
  size_t gray_limit;
  bool gray_overflow;

  /* Counts that the running collection gathers. */
  size_t copied_bytes;
  size_t copied_count;

  size_t collections; /* counts them all */
  size_t major_collections;
  size_t stress;
  size_t stress_count;
  size_t stress_collections;

  scheme__symbol_table symbols;
  scheme__budget budget;
  unsigned capabilities;
  char *library_path;
  idmap_counter counter;
  /* Where inline allocation points without eden, for valid arithmetic. */
  uint8_t no_space;
};

/* Includes the buffers the object owns. */
static size_t object_size(const scheme__object *obj) {
  switch ((scheme_type)obj->type) {
  case SCHEME_TYPE_PAIR:
    return sizeof(scheme__pair);
  case SCHEME_TYPE_STRING: {
    const scheme__string *s = (const scheme__string *)obj;
    return sizeof(*s) + s->length * s->width;
  }
  case SCHEME_TYPE_SYMBOL:
    return sizeof(scheme__symbol) + ((const scheme__symbol *)obj)->len;
  case SCHEME_TYPE_VECTOR:
    return sizeof(scheme__vector) +
           ((const scheme__vector *)obj)->length * sizeof(scheme_value);
  case SCHEME_TYPE_BYTEVECTOR:
    return sizeof(scheme__bytevector) +
           ((const scheme__bytevector *)obj)->length;
  case SCHEME_TYPE_BIGNUM:
    return sizeof(scheme__bignum) +
           bigint_memory_size(((const scheme__bignum *)obj)->value);
  case SCHEME_TYPE_RATNUM:
    return sizeof(scheme__ratnum);
  case SCHEME_TYPE_FLONUM:
    return sizeof(scheme__flonum);
  case SCHEME_TYPE_COMPNUM:
    return sizeof(scheme__compnum);
  case SCHEME_TYPE_PORT:
    return sizeof(scheme__port) + ((const scheme__port *)obj)->cap +
           ((const scheme__port *)obj)->lexer_size;
  case SCHEME_TYPE_CLOSURE:
    return sizeof(scheme__closure) +
           ((const scheme__closure *)obj)->count * sizeof(scheme_value);
  case SCHEME_TYPE_PRIMITIVE:
    return sizeof(scheme__primitive);
  case SCHEME_TYPE_CONTINUATION:
    return sizeof(scheme__continuation) +
           ((const scheme__continuation *)obj)->length * sizeof(scheme_value);
  case SCHEME_TYPE_VALUES:
    return sizeof(scheme__values) +
           ((const scheme__values *)obj)->count * sizeof(scheme_value);
  case SCHEME_TYPE_ERROR_OBJECT:
    return sizeof(scheme__error_object);
  case SCHEME_TYPE_ENVIRONMENT: {
    const scheme__environment *e = (const scheme__environment *)obj;
    return sizeof(*e) + idmap_memory_size(e->cells) +
           (e->imported != NULL ? idmap_memory_size(e->imported) : 0);
  }
  case SCHEME_TYPE_CODE: {
    const scheme__code *c = (const scheme__code *)obj;
    return sizeof(*c) + c->length * sizeof(*c->code) +
           c->line_count * sizeof(*c->lines);
  }
  case SCHEME_TYPE_BOX:
    return sizeof(scheme__box);
  case SCHEME_TYPE_CELL:
    return sizeof(scheme__cell);
  case SCHEME_TYPE_RECORD_TYPE:
    return sizeof(scheme__record_type);
  case SCHEME_TYPE_RECORD:
    return sizeof(scheme__record) +
           ((const scheme__record *)obj)->count * sizeof(scheme_value);
  case SCHEME_TYPE_FOREIGN: {
    const scheme__foreign *f = (const scheme__foreign *)obj;
    return sizeof(*f) + f->count * sizeof(scheme_value) + f->native_size;
  }
  case SCHEME_TYPE_IDENTIFIER:
    return sizeof(scheme__identifier);
  case SCHEME_TYPE_MACRO:
    return sizeof(scheme__macro);
  default:
    assert(!"not a heap type");
    return 0;
  }
}

/* Movable objects that own buffers, which must be freed with them. */
static bool owns_buffers(scheme_type type) {
  return type == SCHEME_TYPE_STRING || type == SCHEME_TYPE_BIGNUM ||
         type == SCHEME_TYPE_CONTINUATION || type == SCHEME_TYPE_FOREIGN;
}

/* Objects that C code refers to by address for long. */
static bool is_pinned_type(scheme_type type) {
  switch (type) {
  case SCHEME_TYPE_SYMBOL:
  case SCHEME_TYPE_CODE:
  case SCHEME_TYPE_CELL:
  case SCHEME_TYPE_ENVIRONMENT:
  case SCHEME_TYPE_PRIMITIVE:
  case SCHEME_TYPE_PORT:
  case SCHEME_TYPE_RECORD_TYPE:
  case SCHEME_TYPE_MACRO:
    return true;
  default:
    return false;
  }
}

/* Frees the buffers an object owns. */
static void finalize(scheme__object *obj) {
  if (obj->type == SCHEME_TYPE_STRING)
    free(((scheme__string *)obj)->data);
  else if (obj->type == SCHEME_TYPE_BIGNUM)
    bigint_free(((scheme__bignum *)obj)->value);
  else if (obj->type == SCHEME_TYPE_PORT)
    scheme__port_finalize((scheme__port *)obj);
  else if (obj->type == SCHEME_TYPE_CONTINUATION)
    free(((scheme__continuation *)obj)->stack);
  else if (obj->type == SCHEME_TYPE_FOREIGN)
    scheme__foreign_finalize((scheme__foreign *)obj);
  else if (obj->type == SCHEME_TYPE_ENVIRONMENT) {
    idmap_free(((scheme__environment *)obj)->cells);
    idmap_free(((scheme__environment *)obj)->imported);
  } else if (obj->type == SCHEME_TYPE_CODE) {
    free(((scheme__code *)obj)->code);
    free(((scheme__code *)obj)->lines);
  }
}

/* Out of memory in the middle of a collection, which cannot be undone. */
static void fail(const char *what) {
  fprintf(stderr, "fatal: out of memory while %s\n", what);
  abort();
}

static bool reserve(object_array *a, size_t extra) {
  if (a->cap - a->len >= extra)
    return true;
  size_t cap = a->cap > 0 ? a->cap : INITIAL_ARRAY;
  while (cap - a->len < extra) {
    if (cap > SIZE_MAX / 2 / sizeof(*a->items))
      return false;
    cap *= 2;
  }
  scheme__object **items = realloc(a->items, cap * sizeof(*items));
  if (items == NULL)
    return false;
  a->items = items;
  a->cap = cap;
  return true;
}

static bool push(object_array *a, scheme__object *obj) {
  if (!reserve(a, 1))
    return false;
  a->items[a->len++] = obj;
  return true;
}

static scheme__object *at(const chunk *c, size_t offset) {
  return (scheme__object *)((char *)c->data + offset);
}

static bool add_chunk(space *s, size_t size) {
  chunk *c = malloc(sizeof(chunk) + size);
  if (c == NULL)
    return false;
  c->next = NULL;
  c->size = size;
  c->used = 0;
  if (s->last != NULL)
    s->last->next = c;
  else
    s->first = c;
  s->last = c;
  return true;
}

/* Bumps the pointer of the last chunk; NULL if it lacks room. */
static scheme__object *take(space *s, size_t size) {
  chunk *c = s->last;
  if (c == NULL || c->size - c->used < size)
    return NULL;
  scheme__object *obj = at(c, c->used);
  c->used += size;
  s->bytes += size;
  s->count++;
  return obj;
}

static scheme__object *take_or_grow(space *s, size_t size, size_t block) {
  scheme__object *obj = take(s, size);
  if (obj == NULL && add_chunk(s, size > block ? size : block))
    obj = take(s, size);
  return obj;
}

static void free_chunks(chunk *c) {
  while (c != NULL) {
    chunk *next = c->next;
    free(c);
    c = next;
  }
}

static bool is_young(scheme_value v) {
  return scheme__is_object(v) && !scheme__object_of(v)->old;
}

static scheme__object **forward_slot(scheme__object *obj) {
  return (scheme__object **)(obj + 1);
}

static void push_gray(scheme_gc *gc, scheme__object *obj) {
  if (gc->gray.len >= gc->gray_limit || !push(&gc->gray, obj))
    gc->gray_overflow = true;
}

/* Copies a young object, or any movable one in a major collection. */
static scheme__object *copy(scheme_gc *gc, scheme__object *obj) {
  size_t size = obj->size;
  bool promote = gc->major || (obj->gc & FLAG_SURVIVOR) ||
                 gc->survivors.bytes + size > gc->nursery_size;
  space *to = promote ? &gc->old : &gc->survivors;
  scheme__object *new = take_or_grow(to, size, BLOCK_SIZE);
  if (new == NULL)
    fail("copying objects");
  memcpy(new, obj, size);
  new->old = promote;
  new->remembered = false;
  new->marked = gc->head.color;
  new->gc = (uint8_t)((promote ? 0 : FLAG_SURVIVOR) | FLAG_FRESH);
  obj->type = TYPE_FORWARD;
  *forward_slot(obj) = new;
  gc->copied_bytes += size;
  gc->copied_count++;
  return new;
}

/* The value v has after the collection, copying its object if need be. */
static scheme_value evacuate(scheme_gc *gc, scheme_value v) {
  if (!scheme__is_object(v))
    return v;
  scheme__object *obj = scheme__object_of(v);
  if (obj->type == TYPE_FORWARD)
    return scheme__value_of(*forward_slot(obj));
  if (obj->gc & FLAG_PINNED) {
    if (gc->major && !obj->marked) {
      obj->marked = true;
      push_gray(gc, obj);
    }
    return v;
  }
  if (gc->major ? obj->marked == gc->head.color
                : (obj->gc & FLAG_FRESH) || obj->old)
    return v;
  return scheme__value_of(copy(gc, obj));
}

/*
 * Updates a field; 1 if it then refers to a young object. Results are
 * combined with | so that every field is visited.
 */
static unsigned visit(scheme_gc *gc, scheme_value *field) {
  if (gc->checking) {
    if (is_young(*field))
      gc->check_failed = true;
    return 0;
  }
  *field = evacuate(gc, *field);
  return is_young(*field) ? 1 : 0;
}

static unsigned visit_all(scheme_gc *gc, scheme_value *fields, size_t n) {
  unsigned young = 0;
  for (size_t k = 0; k < n; k++)
    young |= visit(gc, &fields[k]);
  return young;
}

/* Updates the fields of obj; true if one refers to a young object. */
static bool scan_object(scheme_gc *gc, scheme__object *obj) {
  obj->gc &= (uint8_t)~FLAG_FRESH;
  switch ((scheme_type)obj->type) {
  case SCHEME_TYPE_PAIR: {
    scheme__pair *p = (scheme__pair *)obj;
    return visit(gc, &p->car) | visit(gc, &p->cdr);
  }
  case SCHEME_TYPE_VECTOR: {
    scheme__vector *v = (scheme__vector *)obj;
    return visit_all(gc, v->elements, v->length);
  }
  case SCHEME_TYPE_RATNUM: {
    scheme__ratnum *r = (scheme__ratnum *)obj;
    return visit(gc, &r->numerator) | visit(gc, &r->denominator);
  }
  case SCHEME_TYPE_COMPNUM: {
    scheme__compnum *c = (scheme__compnum *)obj;
    return visit(gc, &c->real) | visit(gc, &c->imag);
  }
  case SCHEME_TYPE_CLOSURE: {
    scheme__closure *c = (scheme__closure *)obj;
    return visit(gc, &c->code) | visit_all(gc, c->free, c->count);
  }
  case SCHEME_TYPE_CONTINUATION: {
    scheme__continuation *k = (scheme__continuation *)obj;
    return visit(gc, &k->winders) | visit_all(gc, k->stack, k->length);
  }
  case SCHEME_TYPE_VALUES: {
    scheme__values *v = (scheme__values *)obj;
    return visit_all(gc, v->values, v->count);
  }
  case SCHEME_TYPE_ERROR_OBJECT: {
    scheme__error_object *e = (scheme__error_object *)obj;
    return visit(gc, &e->message) | visit(gc, &e->irritants) |
           visit(gc, &e->file) | visit(gc, &e->tag);
  }
  case SCHEME_TYPE_ENVIRONMENT: {
    /* Its symbols and cells never move, so the maps stay as they are. */
    scheme__environment *e = (scheme__environment *)obj;
    size_t index = 0;
    uintptr_t symbol, cell;
    unsigned young = 0;
    while (idmap_next(e->cells, &index, &symbol, &cell)) {
      scheme_value v = cell;
      young |= visit(gc, &v);
      assert(v == cell);
    }
    /* The cells imported stay, which defining a variable reads. */
    index = 0;
    while (e->imported != NULL &&
           idmap_next(e->imported, &index, &symbol, &cell)) {
      scheme_value v = cell;
      young |= visit(gc, &v);
      assert(v == cell);
    }
    return young | visit(gc, &e->system);
  }
  case SCHEME_TYPE_CODE: {
    scheme__code *c = (scheme__code *)obj;
    return visit(gc, &c->constants) | visit(gc, &c->name);
  }
  case SCHEME_TYPE_BOX:
    return visit(gc, &((scheme__box *)obj)->value);
  case SCHEME_TYPE_CELL: {
    scheme__cell *c = (scheme__cell *)obj;
    return visit(gc, &c->name) | visit(gc, &c->value);
  }
  case SCHEME_TYPE_RECORD_TYPE: {
    scheme__record_type *t = (scheme__record_type *)obj;
    return visit(gc, &t->name) | visit(gc, &t->fields);
  }
  case SCHEME_TYPE_RECORD: {
    scheme__record *r = (scheme__record *)obj;
    return visit(gc, &r->type) | visit_all(gc, r->fields, r->count);
  }
  case SCHEME_TYPE_FOREIGN: {
    scheme__foreign *f = (scheme__foreign *)obj;
    return visit_all(gc, f->slots, f->count);
  }
  case SCHEME_TYPE_PRIMITIVE:
    return visit(gc, &((scheme__primitive *)obj)->state);
  case SCHEME_TYPE_IDENTIFIER: {
    scheme__identifier *id = (scheme__identifier *)obj;
    return visit(gc, &id->name) | visit(gc, &id->env) | visit(gc, &id->token);
  }
  case SCHEME_TYPE_MACRO: {
    scheme__macro *m = (scheme__macro *)obj;
    return visit(gc, &m->name) | visit(gc, &m->literals) |
           visit(gc, &m->rules) | visit(gc, &m->ellipsis) | visit(gc, &m->env) |
           visit(gc, &m->token);
  }
  case SCHEME_TYPE_STRING:
  case SCHEME_TYPE_SYMBOL:
  case SCHEME_TYPE_BYTEVECTOR:
  case SCHEME_TYPE_BIGNUM:
  case SCHEME_TYPE_FLONUM:
  case SCHEME_TYPE_PORT:
    return false;
  default:
    assert(!"not a heap type");
    return false;
  }
}

void scheme__gc_remember(scheme_gc *gc, scheme__object *obj) {
  /* Left unremembered on failure, so that the barrier tries again. */
  if (!push(&gc->remembered, obj)) {
    gc->remembered_lost = true;
    return;
  }
  obj->remembered = true;
}

/* Scans the objects copied into a space since the cursor; true if any. */
static bool scan_space(scheme_gc *gc, space *s, cursor *cur) {
  if (cur->c == NULL) {
    cur->c = s->first;
    cur->offset = 0;
    if (cur->c == NULL)
      return false;
  }
  bool any = false;
  for (;;) {
    while (cur->offset < cur->c->used) {
      scheme__object *obj = at(cur->c, cur->offset);
      cur->offset += obj->size;
      /* A promoted object that refers to a survivor must be remembered. */
      if (scan_object(gc, obj) && obj->old)
        scheme__gc_remember(gc, obj);
      any = true;
    }
    if (cur->c->next == NULL)
      return any;
    cur->c = cur->c->next;
    cur->offset = 0;
  }
}

static bool scan_gray(scheme_gc *gc) {
  bool any = false;
  while (gc->gray.len > 0) {
    scan_object(gc, gc->gray.items[--gc->gray.len]);
    any = true;
  }
  if (gc->gray_overflow) {
    /* Marked objects whose fields were missed are found among all. */
    gc->gray_overflow = false;
    for (size_t i = 0; i < gc->pinned.len; i++) {
      if (gc->pinned.items[i]->marked)
        scan_object(gc, gc->pinned.items[i]);
    }
    any = true;
  }
  return any;
}

/* Keeps the remembered objects that still refer to young ones. */
static void scan_remembered(scheme_gc *gc) {
  object_array *r = &gc->remembered;
  size_t n = r->len;
  r->len = 0;
  for (size_t i = 0; i < n; i++) {
    scheme__object *obj = r->items[i];
    obj->remembered = false;
    if (scan_object(gc, obj)) {
      obj->remembered = true;
      r->items[r->len++] = obj;
    }
  }
}

static void forget_remembered(scheme_gc *gc) {
  for (size_t i = 0; i < gc->remembered.len; i++)
    gc->remembered.items[i]->remembered = false;
  gc->remembered.len = 0;
  gc->remembered_lost = false;
}

/* Whether an object outlived the running collection, and where it went. */
static scheme__object *survivor_of(const scheme_gc *gc, scheme__object *obj) {
  if (obj->type == TYPE_FORWARD)
    return *forward_slot(obj);
  if (obj->gc & FLAG_PINNED)
    return !gc->major || obj->marked ? obj : NULL;
  return obj->old && !gc->major ? obj : NULL;
}

/* Finalizes the dead owners of buffers; the others move to their list. */
static void sweep_owners(scheme_gc *gc, object_array *list, size_t *freed) {
  size_t n = list->len;
  list->len = 0;
  for (size_t i = 0; i < n; i++) {
    scheme__object *obj = list->items[i];
    scheme__object *alive = survivor_of(gc, obj);
    if (alive == NULL) {
      *freed += object_size(obj) - obj->size;
      finalize(obj);
    } else if (alive->old && list == &gc->young_owners) {
      gc->old_owners.items[gc->old_owners.len++] = alive;
    } else {
      list->items[list->len++] = alive;
    }
  }
}

/* A key is the address of an object plus less than its alignment. */
static uintptr_t rekey(void *context, uintptr_t key) {
  uintptr_t offset = key & 7;
  scheme__object *alive =
      survivor_of(context, (scheme__object *)(key - offset));
  return alive != NULL ? (uintptr_t)alive + offset : 0;
}

/* Frees the unmarked pinned objects; returns how many. */
static size_t sweep_pinned(scheme_gc *gc, size_t *freed) {
  size_t n = gc->pinned.len;
  gc->pinned.len = 0;
  for (size_t i = 0; i < n; i++) {
    scheme__object *obj = gc->pinned.items[i];
    if (obj->marked) {
      obj->marked = false;
      gc->pinned.items[gc->pinned.len++] = obj;
    } else {
      *freed += object_size(obj);
      finalize(obj);
      free(obj);
    }
  }
  return n - gc->pinned.len;
}

/* Gives eden one empty block of the nursery size. */
static void renew_eden(scheme_gc *gc, chunk *old) {
#ifdef SCHEME_GC_FRESH_SPACES
  /* Freed memory lets memory checkers catch stale addresses. */
  free_chunks(old);
  old = NULL;
#endif
  if (old != NULL && old->size == gc->nursery_size) {
    free_chunks(old->next);
    old->next = NULL;
    old->used = 0;
    gc->eden.first = gc->eden.last = old;
  } else {
    free_chunks(old);
    if (!add_chunk(&gc->eden, gc->nursery_size))
      gc->eden.first = gc->eden.last = NULL;
  }
}

/*
 * Grows the nursery when most young objects survived, since they would have
 * died later, and shrinks it again when few survived. Objects are counted
 * rather than bytes, so that one large survivor does not count as many.
 */
static void adapt_nursery(scheme_gc *gc, size_t young) {
  size_t survived = gc->copied_count;
  size_t most = gc->base_nursery_size * MAX_NURSERY_GROWTH;
  if (survived > young / 2 && gc->nursery_size <= most / 2)
    gc->nursery_size *= 2;
  else if (survived < young / 8 && gc->nursery_size > gc->base_nursery_size)
    gc->nursery_size /= 2;
}

/* Takes the objects carved inline into the counters of eden. */
static void flush(scheme_gc *gc) {
  size_t bytes = (size_t)(gc->head.bump - gc->mark);
  if (bytes == 0)
    return;
  gc->eden.last->used += bytes;
  gc->eden.bytes += bytes;
  gc->eden.count += gc->head.bumped;
  gc->allocated += bytes;
  gc->young_bytes += bytes;
  gc->object_count += gc->head.bumped;
  gc->head.bumped = 0;
  gc->mark = gc->head.bump;
}

/* Lets inline allocation go on in eden, as far as the nursery allows. */
static void refresh(scheme_gc *gc) {
  chunk *c = gc->eden.last;
  if (c == NULL) {
    gc->head.bump = gc->head.limit = gc->mark = &gc->no_space;
    return;
  }
  size_t room = c->size - c->used;
  size_t budget = gc->young_bytes < gc->nursery_size
                      ? gc->nursery_size - gc->young_bytes
                      : 0;
  /* Inline allocation stays within the limit. */
  size_t left = gc->allocated < gc->limit ? gc->limit - gc->allocated : 0;
  if (left < budget)
    budget = left;
  /* In the stress mode every allocation goes the slow way, which counts. */
  if (gc->stress > 0)
    room = 0;
  gc->head.bump = gc->mark = (uint8_t *)at(c, c->used);
  gc->head.limit = gc->head.bump + (room < budget ? room : budget);
}

/*
 * Sets the heap size that calls for a major collection, but halfway to the
 * limit at most, so that garbage born old, such as ports and code, goes
 * while there is room for what cannot collect, such as the compiler.
 */
static void set_major_threshold(scheme_gc *gc, size_t bytes) {
  size_t room = gc->limit > gc->allocated ? gc->limit - gc->allocated : 0;
  size_t most = gc->allocated + room / 2;
  gc->major_threshold = bytes < most ? bytes : most;
}

static void collect(scheme_gc *gc, bool major) {
  if (gc->inhibit > 0 || gc->collecting)
    return;
  flush(gc);
  /* A collection is much work within a step. */
  scheme__budget_poll(&gc->budget);
  gc->collecting = true;
  gc->collections++;
  major = major || gc->remembered_lost;
  if (major)
    gc->major_collections++;
  assert(major || scheme__gc_check_barriers(gc));
  gc->major = major;
  /*
   * Movable objects copied by a major collection get the new color as their
   * mark, so that it tells them from those yet to be copied.
   */
  if (major)
    gc->head.color = !gc->head.color;
  gc->copied_bytes = gc->copied_count = 0;
  if (!reserve(&gc->old_owners, gc->young_owners.len))
    fail("collecting");

  space eden = gc->eden;
  space survivors = gc->survivors;
  space old = gc->old;
  gc->eden = gc->survivors = (space){0};
  cursor in_survivors = {NULL, 0};
  cursor in_old = {old.last, old.last != NULL ? old.last->used : 0};
  if (major)
    gc->old = (space){0}, in_old.c = NULL;

  for (scheme__gc_root *r = gc->head.roots; r != NULL; r = r->prev) {
    for (size_t i = 0; i < r->count; i++)
      r->values[i] = evacuate(gc, r->values[i]);
  }
  if (major)
    forget_remembered(gc);
  else
    scan_remembered(gc);
  for (;;) {
    bool any = scan_space(gc, &gc->survivors, &in_survivors);
    any |= scan_space(gc, &gc->old, &in_old);
    any |= scan_gray(gc);
    if (!any)
      break;
  }

  /* Old owners first, so that young ones just promoted are not swept. */
  size_t freed = 0;
  if (major) {
    sweep_owners(gc, &gc->old_owners, &freed);
    scheme__symbol_table_remove_unmarked(&gc->symbols, false);
  }
  sweep_owners(gc, &gc->young_owners, &freed);
  for (scheme__gc_weak_map *w = gc->weak_maps; w != NULL; w = w->next) {
    if (*w->map != NULL && !idmap_rekey(*w->map, rekey, gc))
      fail("updating maps");
  }

  size_t young = eden.count + survivors.count;
  size_t from_bytes = eden.bytes + survivors.bytes;
  size_t from_count = young;
  if (major) {
    from_count += old.count + sweep_pinned(gc, &freed);
    from_bytes += old.bytes;
    free_chunks(old.first);
  }
  gc->allocated -= from_bytes - gc->copied_bytes + freed;
  gc->object_count -= from_count - gc->copied_count;
  if (major) {
    size_t least = gc->base_nursery_size * MIN_MAJOR_NURSERIES;
    set_major_threshold(gc,
                        gc->allocated > least / 2 ? gc->allocated * 2 : least);
  } else {
    adapt_nursery(gc, young);
  }
  free_chunks(survivors.first);
  renew_eden(gc, eden.first);
  gc->young_bytes = 0;
  gc->major = false;
  gc->collecting = false;
  refresh(gc);
}

void scheme_gc_collect(scheme_gc *gc) { collect(gc, true); }

void scheme__gc_collect_if_due(scheme_gc *gc) {
  flush(gc);
  bool major = gc->allocated > gc->major_threshold;
  if (major || gc->young_bytes > gc->nursery_size)
    collect(gc, major);
  refresh(gc);
}

void scheme__gc_collect_minor(scheme_gc *gc) { collect(gc, false); }

/* Collects first if the size would overfill the nursery. */
static void make_room(scheme_gc *gc, size_t size) {
  if (gc->stress > 0 && ++gc->stress_count >= gc->stress) {
    gc->stress_count = 0;
    collect(gc, ++gc->stress_collections % STRESS_MAJOR_EVERY == 0);
    return;
  }
  if (gc->young_bytes > gc->nursery_size ||
      size > gc->nursery_size - gc->young_bytes)
    collect(gc, gc->allocated > gc->major_threshold ||
                    size > gc->major_threshold - gc->allocated);
}

/* Whether size bytes more stay within the limit, after a full collection. */
static bool fits(scheme_gc *gc, size_t size) {
  if (size <= gc->limit && gc->allocated <= gc->limit - size)
    return true;
  collect(gc, true);
  return size <= gc->limit && gc->allocated <= gc->limit - size;
}

static void init_header(scheme__object *obj, scheme_type type, size_t size,
                        uint8_t flags) {
  obj->type = (uint8_t)type;
  obj->immutable = false;
  obj->old = false;
  obj->remembered = false;
  obj->marked = false;
  obj->gc = flags;
  obj->size = (uint16_t)(size <= UINT16_MAX ? size : 0);
}

/* Rounds the size up to whole words and room for a forwarding address. */
static size_t movable_size(size_t size) {
  size = (size + 7) & ~(size_t)7;
  return size < MIN_OBJECT ? MIN_OBJECT : size;
}

static scheme__object *allocate_pinned(scheme_gc *gc, scheme_type type,
                                       size_t size) {
  make_room(gc, size);
  if (!fits(gc, size))
    return NULL;
  scheme__object *obj = NULL;
  for (int attempt = 0; attempt < 2 && obj == NULL; attempt++) {
    if (attempt > 0)
      collect(gc, true);
    /* Born old, it is remembered until its fields are set. */
    if (reserve(&gc->pinned, 1) && reserve(&gc->remembered, 1))
      obj = malloc(size < MIN_OBJECT ? MIN_OBJECT : size);
  }
  if (obj == NULL)
    return NULL;
  assert(((uintptr_t)obj & 7) == 0);
  init_header(obj, type, size, FLAG_PINNED);
  obj->old = true;
  gc->pinned.items[gc->pinned.len++] = obj;
  scheme__gc_remember(gc, obj);
  gc->allocated += size;
  gc->young_bytes += size;
  gc->object_count++;
  return obj;
}

scheme__object *scheme__gc_allocate_pinned(scheme_gc *gc, scheme_type type,
                                           size_t size) {
  assert(size >= sizeof(scheme__object));
  flush(gc);
  scheme__object *obj = allocate_pinned(gc, type, size);
  refresh(gc);
  return obj;
}

static scheme__object *finish(scheme_gc *gc, scheme__object *obj,
                              scheme_type type, size_t size) {
  assert(obj != NULL);
  init_header(obj, type, size, 0);
  obj->marked = gc->head.color;
  if (owns_buffers(type))
    gc->young_owners.items[gc->young_owners.len++] = obj;
  gc->allocated += size;
  gc->young_bytes += size;
  gc->object_count++;
  return obj;
}

scheme__object *scheme_gc_allocate(scheme_gc *gc, scheme_type type,
                                   size_t size) {
  scheme__object *obj = scheme__gc_allocate_quick(gc, type, size);
  if (obj != NULL)
    return obj;
  assert(size >= sizeof(scheme__object));
  flush(gc);
  if (size > LARGE_OBJECT || is_pinned_type(type)) {
    /* Filling a large object is work, too. */
    scheme__budget_work(&gc->budget, size / sizeof(scheme_value));
    obj = allocate_pinned(gc, type, size);
    refresh(gc);
    return obj;
  }
  size = movable_size(size);
  make_room(gc, size);
  if (!fits(gc, size)) {
    refresh(gc);
    return NULL;
  }
  for (int attempt = 0; attempt < 2 && obj == NULL; attempt++) {
    if (attempt > 0)
      collect(gc, true);
    if (owns_buffers(type) && !reserve(&gc->young_owners, 1))
      continue;
    obj = take(&gc->eden, size);
    if (obj == NULL && gc->inhibit == 0 && gc->eden.last != NULL &&
        gc->eden.last->used > 0)
      collect(gc, false), obj = take(&gc->eden, size);
    if (obj == NULL && add_chunk(&gc->eden, gc->nursery_size))
      obj = take(&gc->eden, size);
  }
  if (obj != NULL)
    finish(gc, obj, type, size);
  refresh(gc);
  return obj;
}

scheme__object *scheme__gc_allocate_quick(scheme_gc *gc, scheme_type type,
                                          size_t size) {
  assert(size >= sizeof(scheme__object));
  size = movable_size(size);
  bool owner = owns_buffers(type);
  if (size > LARGE_OBJECT || is_pinned_type(type) ||
      (owner && gc->young_owners.len == gc->young_owners.cap))
    return NULL;
  scheme__object *obj = scheme__gc_bump(gc, type, size);
  if (obj != NULL && owner)
    gc->young_owners.items[gc->young_owners.len++] = obj;
  return obj;
}

void *scheme__gc_malloc(scheme_gc *gc, size_t size) {
  flush(gc);
  make_room(gc, size);
  if (!fits(gc, size)) {
    refresh(gc);
    return NULL;
  }
  void *buffer = malloc(size);
  if (buffer == NULL) {
    collect(gc, true);
    buffer = malloc(size);
  }
  if (buffer != NULL) {
    gc->allocated += size;
    gc->young_bytes += size;
  }
  refresh(gc);
  return buffer;
}

void scheme__gc_set_limit(scheme_gc *gc, size_t bytes) {
  flush(gc);
  gc->limit = bytes;
  set_major_threshold(gc, gc->major_threshold);
  refresh(gc);
  size_t nursery = bytes / LIMIT_NURSERIES;
  if (nursery < MIN_NURSERY_SIZE)
    nursery = MIN_NURSERY_SIZE;
  if (nursery < gc->base_nursery_size)
    scheme__gc_set_nursery_size(gc, nursery);
}

void scheme__gc_account(scheme_gc *gc, size_t size) {
  flush(gc);
  gc->allocated += size;
  gc->young_bytes += size;
  refresh(gc);
}

bool scheme__gc_try_account(scheme_gc *gc, size_t size) {
  flush(gc);
  bool ok = size <= gc->limit && gc->allocated <= gc->limit - size;
  if (ok) {
    gc->allocated += size;
    gc->young_bytes += size;
  }
  refresh(gc);
  return ok;
}

bool scheme__gc_charge(scheme_gc *gc, size_t size) {
  flush(gc);
  bool ok = fits(gc, size);
  if (ok) {
    gc->allocated += size;
    gc->young_bytes += size;
  }
  refresh(gc);
  return ok;
}

void scheme__gc_release(scheme_gc *gc, void *buffer, size_t size) {
  assert(size <= gc->allocated);
  gc->allocated -= size;
  free(buffer);
}

/* Precedes a temporary buffer, keeping it aligned for any type. */
typedef union {
  struct {
    scheme_gc *gc;
    size_t size; /* header included */
  } h;
  max_align_t align;
} temp_header;

void *scheme__gc_temp_malloc(scheme_gc *gc, size_t size) {
  return scheme__gc_temp_realloc(gc, NULL, size);
}

static void *temp_realloc(scheme_gc *gc, void *buffer, size_t size,
                          bool may_collect) {
  temp_header *old = buffer != NULL ? (temp_header *)buffer - 1 : NULL;
  size_t old_size = old != NULL ? old->h.size : 0;
  if (size > SIZE_MAX - sizeof(temp_header))
    return NULL;
  size += sizeof(temp_header);
  if (size > old_size &&
      !(may_collect ? scheme__gc_charge(gc, size - old_size)
                    : scheme__gc_try_account(gc, size - old_size)))
    return NULL;
  temp_header *p = realloc(old, size);
  if (p == NULL) {
    if (size > old_size)
      gc->allocated -= size - old_size;
    return NULL;
  }
  if (size < old_size)
    gc->allocated -= old_size - size;
  p->h.gc = gc;
  p->h.size = size;
  return p + 1;
}

void *scheme__gc_temp_realloc(scheme_gc *gc, void *buffer, size_t size) {
  return temp_realloc(gc, buffer, size, true);
}

void *scheme__gc_temp_try_realloc(scheme_gc *gc, void *buffer, size_t size) {
  return temp_realloc(gc, buffer, size, false);
}

void scheme__gc_temp_free(void *buffer) {
  if (buffer == NULL)
    return;
  temp_header *p = (temp_header *)buffer - 1;
  scheme__gc_release(p->h.gc, p, p->h.size);
}

/* Whether the old objects of a space refer to young ones unremembered. */
static void check_space(scheme_gc *gc, const space *s) {
  for (chunk *c = s->first; c != NULL; c = c->next) {
    for (size_t offset = 0; offset < c->used;) {
      scheme__object *obj = at(c, offset);
      offset += obj->size;
      if (obj->old && !obj->remembered)
        scan_object(gc, obj);
    }
  }
}

bool scheme__gc_check_barriers(scheme_gc *gc) {
  gc->checking = true;
  gc->check_failed = false;
  check_space(gc, &gc->old);
  for (size_t i = 0; i < gc->pinned.len; i++) {
    if (!gc->pinned.items[i]->remembered)
      scan_object(gc, gc->pinned.items[i]);
  }
  gc->checking = false;
  return !gc->check_failed || gc->remembered_lost;
}

scheme_gc *scheme_gc_new(void) {
  scheme_gc *gc = calloc(1, sizeof(*gc));
  if (gc == NULL)
    return NULL;
  gc->gray_limit = SIZE_MAX;
  gc->limit = SIZE_MAX;
  scheme__budget_init(&gc->budget);
  gc->capabilities = SCHEME__CAPABILITY_ALL;
  gc->library_path = NULL;
  gc->head.bump = gc->head.limit = gc->mark = &gc->no_space;
  scheme__gc_set_nursery_size(gc, NURSERY_SIZE);
  if (gc->eden.first == NULL) {
    free(gc);
    return NULL;
  }
#ifndef NDEBUG
  const char *stress = getenv("SCHEME_GC_STRESS");
  if (stress != NULL)
    scheme__gc_set_stress(gc, strtoul(stress, NULL, 10));
#endif
  return gc;
}

static void finalize_all(object_array *a) {
  for (size_t i = 0; i < a->len; i++)
    finalize(a->items[i]);
  free(a->items);
}

void scheme_gc_free(scheme_gc *gc) {
  if (gc == NULL)
    return;
  finalize_all(&gc->young_owners);
  finalize_all(&gc->old_owners);
  for (size_t i = 0; i < gc->pinned.len; i++) {
    finalize(gc->pinned.items[i]);
    free(gc->pinned.items[i]);
  }
  free(gc->pinned.items);
  free_chunks(gc->eden.first);
  free_chunks(gc->survivors.first);
  free_chunks(gc->old.first);
  free(gc->remembered.items);
  free(gc->gray.items);
  free(gc->symbols.slots);
  free(gc->library_path);
  free(gc);
}

scheme__symbol_table *scheme__gc_symbols(scheme_gc *gc) { return &gc->symbols; }

scheme__budget *scheme__gc_budget(scheme_gc *gc) { return &gc->budget; }

static bool counter_take(void *context, size_t bytes) {
  return scheme__gc_try_account(context, bytes);
}

static void counter_give(void *context, size_t bytes) {
  scheme__gc_release(context, NULL, bytes);
}

const idmap_counter *scheme__gc_counter(scheme_gc *gc) {
  gc->counter = (idmap_counter){counter_take, counter_give, gc};
  return &gc->counter;
}

unsigned scheme__gc_capabilities(const scheme_gc *gc) {
  return gc->capabilities;
}

void scheme__gc_set_capabilities(scheme_gc *gc, unsigned capabilities) {
  gc->capabilities = capabilities;
}

const char *scheme__gc_library_path(const scheme_gc *gc) {
  return gc->library_path;
}

bool scheme__gc_set_library_path(scheme_gc *gc, const char *path) {
  char *copy = NULL;
  if (path != NULL) {
    copy = malloc(strlen(path) + 1);
    if (copy == NULL)
      return false;
    strcpy(copy, path);
  }
  free(gc->library_path);
  gc->library_path = copy;
  return true;
}

size_t scheme__gc_collections(const scheme_gc *gc) { return gc->collections; }

size_t scheme__gc_major_collections(const scheme_gc *gc) {
  return gc->major_collections;
}

bool scheme__gc_is_old(scheme_value v) {
  return scheme__is_object(v) && scheme__object_of(v)->old;
}

bool scheme__gc_is_pinned(scheme_value v) {
  return scheme__is_object(v) && (scheme__object_of(v)->gc & FLAG_PINNED);
}

size_t scheme_gc_object_count(const scheme_gc *gc) {
  return gc->object_count + gc->head.bumped;
}

size_t scheme_gc_allocated_bytes(const scheme_gc *gc) {
  return gc->allocated + (size_t)(gc->head.bump - gc->mark);
}

void scheme__gc_add_weak_map(scheme_gc *gc, scheme__gc_weak_map *w,
                             idmap **map) {
  w->map = map;
  w->prev = NULL;
  w->next = gc->weak_maps;
  if (gc->weak_maps != NULL)
    gc->weak_maps->prev = w;
  gc->weak_maps = w;
}

void scheme__gc_remove_weak_map(scheme_gc *gc, scheme__gc_weak_map *w) {
  if (w->prev != NULL)
    w->prev->next = w->next;
  else
    gc->weak_maps = w->next;
  if (w->next != NULL)
    w->next->prev = w->prev;
}

void scheme__gc_inhibit(scheme_gc *gc) { gc->inhibit++; }

void scheme__gc_allow(scheme_gc *gc) {
  assert(gc->inhibit > 0);
  gc->inhibit--;
}

void scheme__gc_set_gray_limit(scheme_gc *gc, size_t limit) {
  gc->gray_limit = limit;
}

void scheme__gc_set_stress(scheme_gc *gc, size_t every) {
  flush(gc);
  gc->stress = every;
  gc->stress_count = 0;
  refresh(gc);
}

size_t scheme__gc_nursery_size(const scheme_gc *gc) { return gc->nursery_size; }

void scheme__gc_set_nursery_size(scheme_gc *gc, size_t bytes) {
  flush(gc);
  gc->base_nursery_size = bytes;
  gc->nursery_size = bytes;
  set_major_threshold(gc, bytes * MIN_MAJOR_NURSERIES);
  if (gc->eden.first == NULL || gc->eden.first->used == 0) {
    chunk *old = gc->eden.first;
    gc->eden = (space){0};
    renew_eden(gc, old);
  }
  refresh(gc);
}
