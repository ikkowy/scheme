/*
 * Garbage-collected heap.
 *
 * Any allocation may trigger a collection, which frees every object not
 * reachable from a root and moves the others. A C variable that holds a
 * value across an allocation must therefore be registered as a root with
 * SCHEME_GC_PROTECT, and pointers into objects must be taken again.
 *
 * Objects that survive collections become old, and most collections look
 * at young objects only. Every store into a field of an existing object
 * must therefore be followed by scheme__gc_write_barrier(), which the
 * setters such as scheme_set_car() do themselves.
 */

#ifndef SCHEME_GC_H
#define SCHEME_GC_H

#include "budget.h"
#include "idmap.h"
#include "value.h"

#include <assert.h>
#include <stddef.h>

typedef struct scheme_gc scheme_gc;

typedef struct scheme__gc_root {
  scheme_value *values;
  size_t count;
  struct scheme__gc_root *prev;
} scheme__gc_root;

/**
 * Registers the variable var as a root until SCHEME_GC_UNPROTECT.
 *
 * The collector reads var each time it runs, so later assignments to var
 * are protected as well. Registration never fails. Roots must be released
 * in reverse order, before var goes out of scope.
 */
#define SCHEME_GC_PROTECT(gc, var)                                             \
  scheme__gc_root scheme__root_##var = {&(var), 1, NULL};                      \
  scheme__gc_push_root((gc), &scheme__root_##var)

/** Registers every element of the array var, like SCHEME_GC_PROTECT. */
#define SCHEME_GC_PROTECT_ARRAY(gc, var)                                       \
  scheme__gc_root scheme__root_##var = {(var), sizeof(var) / sizeof((var)[0]), \
                                        NULL};                                 \
  scheme__gc_push_root((gc), &scheme__root_##var)

#define SCHEME_GC_UNPROTECT(gc, var)                                           \
  scheme__gc_pop_root((gc), &scheme__root_##var)

static inline void scheme__gc_push_root(scheme_gc *gc, scheme__gc_root *root) {
  scheme__gc_head *head = (scheme__gc_head *)gc;
  root->prev = head->roots;
  head->roots = root;
}

static inline void scheme__gc_pop_root(scheme_gc *gc, scheme__gc_root *root) {
  scheme__gc_head *head = (scheme__gc_head *)gc;
  assert(head->roots == root);
  head->roots = root->prev;
}

/** @return NULL if memory is exhausted. */
scheme_gc *scheme_gc_new(void);

/** Frees the heap together with all objects in it. */
void scheme_gc_free(scheme_gc *gc);

/** Collects all objects, young and old. */
void scheme_gc_collect(scheme_gc *gc);

/**
 * Collects if an allocation would, because the nursery is full or the heap
 * has grown, so that the compiler and the reader, which put off
 * collections, start with room. Objects may move.
 */
void scheme__gc_collect_if_due(scheme_gc *gc);

/** Collects young objects only, unless the write barrier failed. */
void scheme__gc_collect_minor(scheme_gc *gc);

/**
 * Tells whether every old object that refers to a young one is remembered,
 * as the write barrier ensures.
 */
bool scheme__gc_check_barriers(scheme_gc *gc);

/**
 * Allocates an object of size bytes, starting with a scheme__object header,
 * and initializes the header.
 *
 * @return NULL if memory is exhausted, even after a collection.
 */
scheme__object *scheme_gc_allocate(scheme_gc *gc, scheme_type type,
                                   size_t size);

/**
 * Like scheme_gc_allocate(), but the object never moves, so C code may keep
 * its address. It is born old and remembered.
 */
scheme__object *scheme__gc_allocate_pinned(scheme_gc *gc, scheme_type type,
                                           size_t size);

/**
 * Like scheme_gc_allocate(), but returns NULL instead of collecting, so the
 * caller need not protect its values. It may also fail for other reasons.
 */
scheme__object *scheme__gc_allocate_quick(scheme_gc *gc, scheme_type type,
                                          size_t size);

/**
 * Allocates a buffer owned by a heap object, such as the characters of a
 * string. It counts toward the heap size and may trigger a collection.
 *
 * @return NULL if memory is exhausted, even after a collection.
 */
void *scheme__gc_malloc(scheme_gc *gc, size_t size);

/** Frees a buffer from scheme__gc_malloc() of the given size. */
void scheme__gc_release(scheme_gc *gc, void *buffer, size_t size);

/**
 * Allocates a temporary buffer, such as a work stack, counted toward the
 * heap like scheme__gc_charge(), so it may collect. The buffer remembers
 * its size and collector, for scheme__gc_temp_free().
 *
 * @return NULL if memory is exhausted.
 */
void *scheme__gc_temp_malloc(scheme_gc *gc, size_t size);

/**
 * Resizes a buffer from scheme__gc_temp_malloc(), or allocates one if
 * buffer is NULL.
 *
 * @return NULL if memory is exhausted; the buffer is then unchanged.
 */
void *scheme__gc_temp_realloc(scheme_gc *gc, void *buffer, size_t size);

/**
 * Like scheme__gc_temp_realloc(), but never collects, like
 * scheme__gc_try_account(), so that no object moves.
 */
void *scheme__gc_temp_try_realloc(scheme_gc *gc, void *buffer, size_t size);

/** Frees a buffer from scheme__gc_temp_malloc(). Accepts NULL. */
void scheme__gc_temp_free(void *buffer);

/**
 * Counts size bytes like scheme__gc_account() if they stay within the
 * limit, without collecting, so that no object moves. Garbage not yet
 * collected counts, too.
 */
bool scheme__gc_try_account(scheme_gc *gc, size_t size);

/** Counts the memory of idmaps with scheme__gc_try_account(). */
const idmap_counter *scheme__gc_counter(scheme_gc *gc);

/**
 * Counts size bytes like scheme__gc_try_account(), but collects first if
 * they would exceed the limit, so it may move objects.
 */
bool scheme__gc_charge(scheme_gc *gc, size_t size);

/**
 * Limits the bytes the heap may hold, buffers included; SIZE_MAX, the
 * default, means no limit. An allocation beyond it fails as if memory were
 * exhausted. The memory in use may be about twice the limit during a
 * collection, plus the nursery. Under a limit, the nursery shrinks and
 * major collections come earlier.
 */
void scheme__gc_set_limit(scheme_gc *gc, size_t bytes);

/**
 * Counts size bytes toward the heap that an object owns but that were
 * allocated elsewhere. They must be included in the object's size when it
 * is freed.
 */
void scheme__gc_account(scheme_gc *gc, size_t size);

typedef struct scheme__symbol_table scheme__symbol_table;

/** The table of interned symbols, which the collector keeps weakly. */
scheme__symbol_table *scheme__gc_symbols(scheme_gc *gc);

/** What the programs of the collector's instance may spend. */
scheme__budget *scheme__gc_budget(scheme_gc *gc);

/** What the programs of an instance may reach beyond it. */
enum {
  /* Opening, testing and deleting files, and loading and including them. */
  SCHEME__CAPABILITY_FILES = 1,
  /* The command line, environment variables, and exit. */
  SCHEME__CAPABILITY_PROCESS = 2,
  /* The clocks. */
  SCHEME__CAPABILITY_TIME = 4,
  SCHEME__CAPABILITY_ALL = 7
};

/** The capabilities of the collector's instance; all of them by default. */
unsigned scheme__gc_capabilities(const scheme_gc *gc);

void scheme__gc_set_capabilities(scheme_gc *gc, unsigned capabilities);

/**
 * The directories, separated by colons, where libraries are searched after
 * the directory of the importing file; NULL for none, the default.
 */
const char *scheme__gc_library_path(const scheme_gc *gc);

/** Sets the library path to a copy of path; false if out of memory. */
bool scheme__gc_set_library_path(scheme_gc *gc, const char *path);

/** Whether v is an object that never moves. */
bool scheme__gc_is_pinned(scheme_value v);

/** The number of collections so far, each of which may move objects. */
size_t scheme__gc_collections(const scheme_gc *gc);

/**
 * The number of major collections so far, the only ones that move objects
 * that are old.
 */
size_t scheme__gc_major_collections(const scheme_gc *gc);

/** Whether v is an object that survived collections and became old. */
bool scheme__gc_is_old(scheme_value v);

size_t scheme_gc_object_count(const scheme_gc *gc);
size_t scheme_gc_allocated_bytes(const scheme_gc *gc);

/**
 * Limits the stack of pinned objects a major collection has yet to scan,
 * to test collection when it overflows.
 */
void scheme__gc_set_gray_limit(scheme_gc *gc, size_t limit);

/** Collects every so many allocations, or never if 0. */
void scheme__gc_set_stress(scheme_gc *gc, size_t every);

/**
 * Puts off collections until the matching scheme__gc_allow(), for code that
 * keeps values where the collector cannot see them. Calls nest.
 */
void scheme__gc_inhibit(scheme_gc *gc);
void scheme__gc_allow(scheme_gc *gc);

typedef struct scheme__gc_weak_map {
  idmap **map;
  struct scheme__gc_weak_map *prev;
  struct scheme__gc_weak_map *next;
} scheme__gc_weak_map;

/**
 * Registers a map until scheme__gc_remove_weak_map(). Its keys are object
 * addresses, each plus a number less than eight.
 * After each collection the keys of moved objects are updated and those of
 * dead ones dropped. The map does not keep its keys alive.
 */
void scheme__gc_add_weak_map(scheme_gc *gc, scheme__gc_weak_map *w,
                             idmap **map);
void scheme__gc_remove_weak_map(scheme_gc *gc, scheme__gc_weak_map *w);

/**
 * Sets how much may be allocated between collections; tests make it small
 * to collect often.
 */
void scheme__gc_set_nursery_size(scheme_gc *gc, size_t bytes);

/** The size the nursery has grown or shrunk to. */
size_t scheme__gc_nursery_size(const scheme_gc *gc);

#endif
