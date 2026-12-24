#include "gc.h"

#include "bytevector.h"
#include "environment.h"
#include "error_object.h"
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
#include <stdlib.h>

enum {
    MIN_THRESHOLD = 2 * 1024 * 1024,
    INITIAL_MARK_STACK = 256,
    /* Objects up to POOL_CLASSES * POOL_GRAIN bytes live in pools. */
    POOL_GRAIN = 16,
    POOL_CLASSES = 4,
    POOL_BLOCK_SIZE = 64 * 1024,
    /* The type of a pool slot that holds no object. */
    TYPE_FREE = 0xFF
};

/* A block of equal slots for small objects. */
typedef struct pool_block {
    struct pool_block *next;
    size_t slot_size;
    size_t slot_count;
    max_align_t slots[];
} pool_block;

struct scheme_gc {
    /* Objects outside the pools. */
    scheme__object *objects;
    pool_block *blocks[POOL_CLASSES];
    /* Free slots of each class, linked through their next fields. */
    scheme__object *free_slots[POOL_CLASSES];
    size_t min_threshold;
    size_t object_count;
    size_t allocated;
    size_t threshold;       /* collect once allocated would exceed this */
    scheme__gc_root *roots;

    /* Gray objects: marked, but their children are not yet. */
    scheme__object **mark_stack;
    size_t mark_stack_len;
    size_t mark_stack_cap;
    size_t mark_stack_limit;
    bool mark_overflow;

    scheme__symbol_table symbols;
};

/* Includes the buffers the object owns. */
static size_t object_size(const scheme__object *obj)
{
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
        return sizeof(scheme__vector)
               + ((const scheme__vector *)obj)->length * sizeof(scheme_value);
    case SCHEME_TYPE_BYTEVECTOR:
        return sizeof(scheme__bytevector)
               + ((const scheme__bytevector *)obj)->length;
    case SCHEME_TYPE_BIGNUM:
        return sizeof(scheme__bignum)
               + bigint_memory_size(((const scheme__bignum *)obj)->value);
    case SCHEME_TYPE_RATNUM:
        return sizeof(scheme__ratnum);
    case SCHEME_TYPE_FLONUM:
        return sizeof(scheme__flonum);
    case SCHEME_TYPE_COMPNUM:
        return sizeof(scheme__compnum);
    case SCHEME_TYPE_PORT:
        return sizeof(scheme__port) + ((const scheme__port *)obj)->cap;
    case SCHEME_TYPE_CLOSURE:
        return sizeof(scheme__closure)
               + ((const scheme__closure *)obj)->count * sizeof(scheme_value);
    case SCHEME_TYPE_PRIMITIVE:
        return sizeof(scheme__primitive);
    case SCHEME_TYPE_CONTINUATION:
        return sizeof(scheme__continuation)
               + ((const scheme__continuation *)obj)->length
                     * sizeof(scheme_value);
    case SCHEME_TYPE_VALUES:
        return sizeof(scheme__values)
               + ((const scheme__values *)obj)->count * sizeof(scheme_value);
    case SCHEME_TYPE_ERROR_OBJECT:
        return sizeof(scheme__error_object);
    case SCHEME_TYPE_ENVIRONMENT:
        return sizeof(scheme__environment)
               + idmap_memory_size(((const scheme__environment *)obj)->cells);
    case SCHEME_TYPE_CODE: {
        const scheme__code *c = (const scheme__code *)obj;
        return sizeof(*c) + c->length * sizeof(*c->code)
               + c->line_count * sizeof(*c->lines);
    }
    case SCHEME_TYPE_BOX:
        return sizeof(scheme__box);
    case SCHEME_TYPE_CELL:
        return sizeof(scheme__cell);
    case SCHEME_TYPE_RECORD_TYPE:
        return sizeof(scheme__record_type);
    case SCHEME_TYPE_RECORD:
        return sizeof(scheme__record)
               + ((const scheme__record *)obj)->count * sizeof(scheme_value);
    case SCHEME_TYPE_IDENTIFIER:
        return sizeof(scheme__identifier);
    case SCHEME_TYPE_MACRO:
        return sizeof(scheme__macro);
    default:
        assert(!"not a heap type");
        return 0;
    }
}

/* Frees the buffers an object owns. */
static void finalize(scheme__object *obj)
{
    if (obj->type == SCHEME_TYPE_STRING)
        free(((scheme__string *)obj)->data);
    else if (obj->type == SCHEME_TYPE_BIGNUM)
        bigint_free(((scheme__bignum *)obj)->value);
    else if (obj->type == SCHEME_TYPE_PORT)
        scheme__port_finalize((scheme__port *)obj);
    else if (obj->type == SCHEME_TYPE_CONTINUATION)
        free(((scheme__continuation *)obj)->stack);
    else if (obj->type == SCHEME_TYPE_ENVIRONMENT) {
        idmap_free(((scheme__environment *)obj)->cells);
        idmap_free(((scheme__environment *)obj)->imported);
    }
    else if (obj->type == SCHEME_TYPE_CODE) {
        free(((scheme__code *)obj)->code);
        free(((scheme__code *)obj)->lines);
    }
}

/* The pool class of objects of a size, or -1 for none. */
static int size_class(size_t size)
{
#ifdef SCHEME_GC_NO_POOLS
    /* Every object of its own lets memory checkers see each one. */
    (void)size;
    return -1;
#else
    return size <= POOL_CLASSES * POOL_GRAIN
               ? (int)((size + POOL_GRAIN - 1) / POOL_GRAIN) - 1
               : -1;
#endif
}

static scheme__object *slot_at(const pool_block *b, size_t k)
{
    return (scheme__object *)((char *)b->slots + k * b->slot_size);
}

/* Adds a block of free slots to class c. */
static bool add_block(scheme_gc *gc, int c)
{
    size_t slot_size = (size_t)(c + 1) * POOL_GRAIN;
    size_t count = (POOL_BLOCK_SIZE - sizeof(pool_block)) / slot_size;
    pool_block *b = malloc(sizeof(pool_block) + count * slot_size);
    if (b == NULL)
        return false;
    b->slot_size = slot_size;
    b->slot_count = count;
    b->next = gc->blocks[c];
    gc->blocks[c] = b;
    for (size_t k = count; k-- > 0;) {
        scheme__object *slot = slot_at(b, k);
        slot->type = TYPE_FREE;
        slot->next = gc->free_slots[c];
        gc->free_slots[c] = slot;
    }
    return true;
}

/*
 * Pushes a marked object whose children still need marking. If the stack
 * cannot grow, the object stays marked and the overflow is noted, so that
 * a later heap scan reaches its children.
 */
static void push_gray(scheme_gc *gc, scheme__object *obj)
{
    if (gc->mark_stack_len == gc->mark_stack_cap) {
        size_t cap = gc->mark_stack_cap > 0 ? gc->mark_stack_cap * 2
                                            : INITIAL_MARK_STACK;
        if (cap > gc->mark_stack_limit)
            cap = gc->mark_stack_limit;
        scheme__object **stack = NULL;
        if (cap > gc->mark_stack_cap && cap <= SIZE_MAX / sizeof(*stack))
            stack = realloc(gc->mark_stack, cap * sizeof(*stack));
        if (stack == NULL) {
            gc->mark_overflow = true;
            return;
        }
        gc->mark_stack = stack;
        gc->mark_stack_cap = cap;
    }
    gc->mark_stack[gc->mark_stack_len++] = obj;
}

static void mark_value(scheme_gc *gc, scheme_value v)
{
    if (!scheme__is_object(v))
        return;
    scheme__object *obj = scheme__object_of(v);
    if (obj->marked)
        return;
    obj->marked = true;
    push_gray(gc, obj);
}

static void mark_children(scheme_gc *gc, const scheme__object *obj)
{
    switch ((scheme_type)obj->type) {
    case SCHEME_TYPE_PAIR: {
        const scheme__pair *p = (const scheme__pair *)obj;
        mark_value(gc, p->car);
        mark_value(gc, p->cdr);
        break;
    }
    case SCHEME_TYPE_VECTOR: {
        const scheme__vector *v = (const scheme__vector *)obj;
        for (size_t k = 0; k < v->length; k++)
            mark_value(gc, v->elements[k]);
        break;
    }
    case SCHEME_TYPE_RATNUM: {
        const scheme__ratnum *r = (const scheme__ratnum *)obj;
        mark_value(gc, r->numerator);
        mark_value(gc, r->denominator);
        break;
    }
    case SCHEME_TYPE_COMPNUM: {
        const scheme__compnum *c = (const scheme__compnum *)obj;
        mark_value(gc, c->real);
        mark_value(gc, c->imag);
        break;
    }
    case SCHEME_TYPE_CLOSURE: {
        const scheme__closure *c = (const scheme__closure *)obj;
        mark_value(gc, c->code);
        for (size_t k = 0; k < c->count; k++)
            mark_value(gc, c->free[k]);
        break;
    }
    case SCHEME_TYPE_CONTINUATION: {
        const scheme__continuation *k = (const scheme__continuation *)obj;
        mark_value(gc, k->winders);
        for (size_t i = 0; i < k->length; i++)
            mark_value(gc, k->stack[i]);
        break;
    }
    case SCHEME_TYPE_VALUES: {
        const scheme__values *v = (const scheme__values *)obj;
        for (size_t k = 0; k < v->count; k++)
            mark_value(gc, v->values[k]);
        break;
    }
    case SCHEME_TYPE_ERROR_OBJECT: {
        const scheme__error_object *e = (const scheme__error_object *)obj;
        mark_value(gc, e->message);
        mark_value(gc, e->irritants);
        break;
    }
    case SCHEME_TYPE_ENVIRONMENT: {
        const idmap *cells = ((const scheme__environment *)obj)->cells;
        size_t index = 0;
        uintptr_t symbol, cell;
        while (idmap_next(cells, &index, &symbol, &cell))
            mark_value(gc, cell);
        mark_value(gc, ((const scheme__environment *)obj)->system);
        break;
    }
    case SCHEME_TYPE_CODE: {
        const scheme__code *c = (const scheme__code *)obj;
        mark_value(gc, c->constants);
        mark_value(gc, c->name);
        break;
    }
    case SCHEME_TYPE_BOX:
        mark_value(gc, ((const scheme__box *)obj)->value);
        break;
    case SCHEME_TYPE_CELL: {
        const scheme__cell *c = (const scheme__cell *)obj;
        mark_value(gc, c->name);
        mark_value(gc, c->value);
        break;
    }
    case SCHEME_TYPE_RECORD_TYPE: {
        const scheme__record_type *t = (const scheme__record_type *)obj;
        mark_value(gc, t->name);
        mark_value(gc, t->fields);
        break;
    }
    case SCHEME_TYPE_RECORD: {
        const scheme__record *r = (const scheme__record *)obj;
        mark_value(gc, r->type);
        for (size_t k = 0; k < r->count; k++)
            mark_value(gc, r->fields[k]);
        break;
    }
    case SCHEME_TYPE_IDENTIFIER: {
        const scheme__identifier *id = (const scheme__identifier *)obj;
        mark_value(gc, id->name);
        mark_value(gc, id->env);
        mark_value(gc, id->token);
        break;
    }
    case SCHEME_TYPE_MACRO: {
        const scheme__macro *m = (const scheme__macro *)obj;
        mark_value(gc, m->name);
        mark_value(gc, m->literals);
        mark_value(gc, m->rules);
        mark_value(gc, m->ellipsis);
        mark_value(gc, m->env);
        mark_value(gc, m->token);
        break;
    }
    case SCHEME_TYPE_STRING:
    case SCHEME_TYPE_SYMBOL:
    case SCHEME_TYPE_BYTEVECTOR:
    case SCHEME_TYPE_BIGNUM:
    case SCHEME_TYPE_FLONUM:
    case SCHEME_TYPE_PORT:
    case SCHEME_TYPE_PRIMITIVE:
        break;
    default:
        assert(!"not a heap type");
    }
}

static void drain_mark_stack(scheme_gc *gc)
{
    while (gc->mark_stack_len > 0)
        mark_children(gc, gc->mark_stack[--gc->mark_stack_len]);
}

static void mark(scheme_gc *gc)
{
    gc->mark_overflow = false;
    for (const scheme__gc_root *r = gc->roots; r != NULL; r = r->prev) {
        for (size_t i = 0; i < r->count; i++) {
            mark_value(gc, r->values[i]);
            drain_mark_stack(gc);
        }
    }

    /* Marked objects whose children were lost are found by a heap scan. */
    while (gc->mark_overflow) {
        gc->mark_overflow = false;
        for (const scheme__object *o = gc->objects; o != NULL; o = o->next) {
            if (o->marked) {
                mark_children(gc, o);
                drain_mark_stack(gc);
            }
        }
        for (int c = 0; c < POOL_CLASSES; c++) {
            for (const pool_block *b = gc->blocks[c]; b != NULL; b = b->next) {
                for (size_t k = 0; k < b->slot_count; k++) {
                    const scheme__object *o = slot_at(b, k);
                    if (o->type != TYPE_FREE && o->marked) {
                        mark_children(gc, o);
                        drain_mark_stack(gc);
                    }
                }
            }
        }
    }
}

static void release(scheme_gc *gc, scheme__object *obj)
{
    gc->allocated -= object_size(obj);
    gc->object_count--;
    finalize(obj);
}

/*
 * Frees the dead objects of a class and gives back blocks left empty. The
 * free slots of the other blocks make up the free list anew.
 */
static void sweep_pool(scheme_gc *gc, int c)
{
    gc->free_slots[c] = NULL;
    pool_block **link = &gc->blocks[c];
    while (*link != NULL) {
        pool_block *b = *link;
        scheme__object *free_slots = gc->free_slots[c];
        size_t live = 0;
        for (size_t k = 0; k < b->slot_count; k++) {
            scheme__object *o = slot_at(b, k);
            if (o->type != TYPE_FREE && o->marked) {
                o->marked = false;
                live++;
                continue;
            }
            if (o->type != TYPE_FREE) {
                release(gc, o);
                o->type = TYPE_FREE;
            }
            o->next = free_slots;
            free_slots = o;
        }
        if (live == 0) {
            *link = b->next;
            free(b);
        } else {
            gc->free_slots[c] = free_slots;
            link = &b->next;
        }
    }
}

static void sweep(scheme_gc *gc)
{
    scheme__object **link = &gc->objects;
    while (*link != NULL) {
        scheme__object *obj = *link;
        if (obj->marked) {
            obj->marked = false;
            link = &obj->next;
        } else {
            *link = obj->next;
            release(gc, obj);
            free(obj);
        }
    }
    for (int c = 0; c < POOL_CLASSES; c++)
        sweep_pool(gc, c);
}

scheme_gc *scheme_gc_new(void)
{
    scheme_gc *gc = calloc(1, sizeof(*gc));
    if (gc == NULL)
        return NULL;
    gc->min_threshold = MIN_THRESHOLD;
    gc->threshold = MIN_THRESHOLD;
    gc->mark_stack_limit = SIZE_MAX;
    return gc;
}

void scheme_gc_free(scheme_gc *gc)
{
    if (gc == NULL)
        return;
    scheme__object *obj = gc->objects;
    while (obj != NULL) {
        scheme__object *next = obj->next;
        finalize(obj);
        free(obj);
        obj = next;
    }
    for (int c = 0; c < POOL_CLASSES; c++) {
        pool_block *b = gc->blocks[c];
        while (b != NULL) {
            pool_block *next = b->next;
            for (size_t k = 0; k < b->slot_count; k++) {
                if (slot_at(b, k)->type != TYPE_FREE)
                    finalize(slot_at(b, k));
            }
            free(b);
            b = next;
        }
    }
    free(gc->mark_stack);
    free(gc->symbols.slots);
    free(gc);
}

void scheme_gc_collect(scheme_gc *gc)
{
    mark(gc);
    scheme__symbol_table_remove_unmarked(&gc->symbols);
    sweep(gc);
    gc->threshold = gc->allocated > gc->min_threshold / 2
                        ? gc->allocated * 2
                        : gc->min_threshold;
}

/* Collects first if the size would pass the threshold. */
static void make_room(scheme_gc *gc, size_t size)
{
    if (gc->allocated > gc->threshold || size > gc->threshold - gc->allocated)
        scheme_gc_collect(gc);
}

void *scheme__gc_malloc(scheme_gc *gc, size_t size)
{
    make_room(gc, size);
    void *buffer = malloc(size);
    if (buffer == NULL) {
        scheme_gc_collect(gc);
        buffer = malloc(size);
        if (buffer == NULL)
            return NULL;
    }
    gc->allocated += size;
    return buffer;
}

static scheme__object *take_slot(scheme_gc *gc, int c)
{
    if (gc->free_slots[c] == NULL && !add_block(gc, c)) {
        scheme_gc_collect(gc);
        if (gc->free_slots[c] == NULL && !add_block(gc, c))
            return NULL;
    }
    scheme__object *slot = gc->free_slots[c];
    gc->free_slots[c] = slot->next;
    return slot;
}

void scheme__gc_account(scheme_gc *gc, size_t size)
{
    gc->allocated += size;
}

void scheme__gc_release(scheme_gc *gc, void *buffer, size_t size)
{
    assert(size <= gc->allocated);
    gc->allocated -= size;
    free(buffer);
}

scheme__object *scheme_gc_allocate(scheme_gc *gc, scheme_type type,
                                   size_t size)
{
    assert(size >= sizeof(scheme__object));
    int c = size_class(size);
    scheme__object *obj;
    if (c >= 0) {
        make_room(gc, size);
        obj = take_slot(gc, c);
        if (obj == NULL)
            return NULL;
        gc->allocated += size;
    } else {
        obj = scheme__gc_malloc(gc, size);
        if (obj == NULL)
            return NULL;
        obj->next = gc->objects;
        gc->objects = obj;
    }
    assert(((uintptr_t)obj & 7) == 0);

    obj->type = (uint8_t)type;
    obj->marked = false;
    obj->immutable = false;
    gc->object_count++;
    return obj;
}

scheme__symbol_table *scheme__gc_symbols(scheme_gc *gc)
{
    return &gc->symbols;
}

size_t scheme_gc_object_count(const scheme_gc *gc)
{
    return gc->object_count;
}

size_t scheme_gc_allocated_bytes(const scheme_gc *gc)
{
    return gc->allocated;
}

void scheme__gc_push_root(scheme_gc *gc, scheme__gc_root *root)
{
    root->prev = gc->roots;
    gc->roots = root;
}

void scheme__gc_pop_root(scheme_gc *gc, scheme__gc_root *root)
{
    assert(gc->roots == root);
    gc->roots = root->prev;
}

void scheme__gc_set_mark_stack_limit(scheme_gc *gc, size_t limit)
{
    gc->mark_stack_limit = limit;
}

size_t scheme__gc_pool_bytes(const scheme_gc *gc)
{
    size_t total = 0;
    for (int c = 0; c < POOL_CLASSES; c++) {
        for (const pool_block *b = gc->blocks[c]; b != NULL; b = b->next)
            total += sizeof(*b) + b->slot_count * b->slot_size;
    }
    return total;
}

void scheme__gc_set_min_threshold(scheme_gc *gc, size_t bytes)
{
    gc->min_threshold = bytes;
    gc->threshold = bytes;
}
