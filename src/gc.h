/*
 * Garbage-collected heap.
 *
 * Objects are reclaimed by mark and sweep. Any allocation may trigger a
 * collection, which frees every object not reachable from a root. A C
 * variable that holds a value across an allocation must therefore be
 * registered as a root with SCHEME_GC_PROTECT.
 */

#ifndef SCHEME_GC_H
#define SCHEME_GC_H

#include "value.h"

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
#define SCHEME_GC_PROTECT(gc, var)                                         \
    scheme__gc_root scheme__root_##var = { &(var), 1, NULL };              \
    scheme__gc_push_root((gc), &scheme__root_##var)

/** Registers every element of the array var, like SCHEME_GC_PROTECT. */
#define SCHEME_GC_PROTECT_ARRAY(gc, var)                                   \
    scheme__gc_root scheme__root_##var = {                                 \
        (var), sizeof(var) / sizeof((var)[0]), NULL                        \
    };                                                                     \
    scheme__gc_push_root((gc), &scheme__root_##var)

#define SCHEME_GC_UNPROTECT(gc, var)                                       \
    scheme__gc_pop_root((gc), &scheme__root_##var)

void scheme__gc_push_root(scheme_gc *gc, scheme__gc_root *root);
void scheme__gc_pop_root(scheme_gc *gc, scheme__gc_root *root);

/** @return NULL if memory is exhausted. */
scheme_gc *scheme_gc_new(void);

/** Frees the heap together with all objects in it. */
void scheme_gc_free(scheme_gc *gc);

void scheme_gc_collect(scheme_gc *gc);

/**
 * Allocates an object of size bytes, starting with a scheme__object header,
 * and initializes the header.
 *
 * @return NULL if memory is exhausted, even after a collection.
 */
scheme__object *scheme_gc_allocate(scheme_gc *gc, scheme_type type,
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
 * Counts size bytes toward the heap that an object owns but that were
 * allocated elsewhere. They must be included in the object's size when it
 * is freed.
 */
void scheme__gc_account(scheme_gc *gc, size_t size);

typedef struct scheme__symbol_table scheme__symbol_table;

/** The table of interned symbols, which the collector keeps weakly. */
scheme__symbol_table *scheme__gc_symbols(scheme_gc *gc);

size_t scheme_gc_object_count(const scheme_gc *gc);
size_t scheme_gc_allocated_bytes(const scheme_gc *gc);

/** Limits the mark stack, to test collection when it overflows. */
void scheme__gc_set_mark_stack_limit(scheme_gc *gc, size_t limit);

/**
 * Sets how much may be allocated between collections at least; tests make
 * it small to collect often.
 */
void scheme__gc_set_min_threshold(scheme_gc *gc, size_t bytes);

/** The memory of the blocks that hold small objects, used or free. */
size_t scheme__gc_pool_bytes(const scheme_gc *gc);

#endif
