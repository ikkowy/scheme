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
    NURSERY_SIZE = 2 * 1024 * 1024,
    /* The nursery grows while most young objects survive, up to this. */
    MAX_NURSERY_GROWTH = 8,
    /* Old objects may grow to this many nurseries before a full collection. */
    MIN_MAJOR_NURSERIES = 4,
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

/*
 * Objects that survive a collection become old and stay where they are.
 * A minor collection marks and sweeps only the young ones; old objects that
 * may refer to young ones are remembered by the write barrier.
 */
struct scheme_gc {
    /* Objects allocated since the last collection. */
    scheme__object *young;
    /* Old objects outside the pools; the others are found in the blocks. */
    scheme__object *objects;
    pool_block *blocks[POOL_CLASSES];
    /* Free slots of each class, linked through their next fields. */
    scheme__object *free_slots[POOL_CLASSES];
    size_t object_count;
    /* Objects after the last collection, which are all old. */
    size_t old_count;
    size_t allocated;
    /* Allocated since the last collection; a collection follows past it. */
    size_t young_bytes;
    size_t nursery_size;
    size_t base_nursery_size;
    /* Allocated after the last collection, then by old objects only. */
    size_t old_bytes;
    size_t major_threshold;
    scheme__gc_root *roots;

    /* Old objects written since the last collection. */
    scheme__object **remembered;
    size_t remembered_len;
    size_t remembered_cap;
    /* An old object could not be remembered: only a major collection helps. */
    bool remembered_lost;
    /* The running collection spares old objects. */
    bool minor;
    /* Instead of marking, children are checked for missing barriers. */
    bool checking;
    bool check_failed;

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
    if (obj->marked || (gc->minor && obj->old))
        return;
    obj->marked = true;
    push_gray(gc, obj);
}

/* A child of the object mark_children() is called for. */
static void visit(scheme_gc *gc, scheme_value v)
{
    if (!gc->checking)
        mark_value(gc, v);
    else if (scheme__is_object(v) && !scheme__object_of(v)->old)
        gc->check_failed = true;
}

static void mark_children(scheme_gc *gc, const scheme__object *obj)
{
    switch ((scheme_type)obj->type) {
    case SCHEME_TYPE_PAIR: {
        const scheme__pair *p = (const scheme__pair *)obj;
        visit(gc, p->car);
        visit(gc, p->cdr);
        break;
    }
    case SCHEME_TYPE_VECTOR: {
        const scheme__vector *v = (const scheme__vector *)obj;
        for (size_t k = 0; k < v->length; k++)
            visit(gc, v->elements[k]);
        break;
    }
    case SCHEME_TYPE_RATNUM: {
        const scheme__ratnum *r = (const scheme__ratnum *)obj;
        visit(gc, r->numerator);
        visit(gc, r->denominator);
        break;
    }
    case SCHEME_TYPE_COMPNUM: {
        const scheme__compnum *c = (const scheme__compnum *)obj;
        visit(gc, c->real);
        visit(gc, c->imag);
        break;
    }
    case SCHEME_TYPE_CLOSURE: {
        const scheme__closure *c = (const scheme__closure *)obj;
        visit(gc, c->code);
        for (size_t k = 0; k < c->count; k++)
            visit(gc, c->free[k]);
        break;
    }
    case SCHEME_TYPE_CONTINUATION: {
        const scheme__continuation *k = (const scheme__continuation *)obj;
        visit(gc, k->winders);
        for (size_t i = 0; i < k->length; i++)
            visit(gc, k->stack[i]);
        break;
    }
    case SCHEME_TYPE_VALUES: {
        const scheme__values *v = (const scheme__values *)obj;
        for (size_t k = 0; k < v->count; k++)
            visit(gc, v->values[k]);
        break;
    }
    case SCHEME_TYPE_ERROR_OBJECT: {
        const scheme__error_object *e = (const scheme__error_object *)obj;
        visit(gc, e->message);
        visit(gc, e->irritants);
        break;
    }
    case SCHEME_TYPE_ENVIRONMENT: {
        const idmap *cells = ((const scheme__environment *)obj)->cells;
        size_t index = 0;
        uintptr_t symbol, cell;
        while (idmap_next(cells, &index, &symbol, &cell))
            visit(gc, cell);
        visit(gc, ((const scheme__environment *)obj)->system);
        break;
    }
    case SCHEME_TYPE_CODE: {
        const scheme__code *c = (const scheme__code *)obj;
        visit(gc, c->constants);
        visit(gc, c->name);
        break;
    }
    case SCHEME_TYPE_BOX:
        visit(gc, ((const scheme__box *)obj)->value);
        break;
    case SCHEME_TYPE_CELL: {
        const scheme__cell *c = (const scheme__cell *)obj;
        visit(gc, c->name);
        visit(gc, c->value);
        break;
    }
    case SCHEME_TYPE_RECORD_TYPE: {
        const scheme__record_type *t = (const scheme__record_type *)obj;
        visit(gc, t->name);
        visit(gc, t->fields);
        break;
    }
    case SCHEME_TYPE_RECORD: {
        const scheme__record *r = (const scheme__record *)obj;
        visit(gc, r->type);
        for (size_t k = 0; k < r->count; k++)
            visit(gc, r->fields[k]);
        break;
    }
    case SCHEME_TYPE_IDENTIFIER: {
        const scheme__identifier *id = (const scheme__identifier *)obj;
        visit(gc, id->name);
        visit(gc, id->env);
        visit(gc, id->token);
        break;
    }
    case SCHEME_TYPE_MACRO: {
        const scheme__macro *m = (const scheme__macro *)obj;
        visit(gc, m->name);
        visit(gc, m->literals);
        visit(gc, m->rules);
        visit(gc, m->ellipsis);
        visit(gc, m->env);
        visit(gc, m->token);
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

static void mark_list(scheme_gc *gc, const scheme__object *list)
{
    for (const scheme__object *o = list; o != NULL; o = o->next) {
        if (o->marked) {
            mark_children(gc, o);
            drain_mark_stack(gc);
        }
    }
}

static void mark_remembered(scheme_gc *gc)
{
    for (size_t i = 0; i < gc->remembered_len; i++) {
        mark_children(gc, gc->remembered[i]);
        drain_mark_stack(gc);
    }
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
    if (gc->minor)
        mark_remembered(gc);

    /*
     * Marked objects whose children were lost are found by a heap scan. In
     * a minor collection, only young objects get marked.
     */
    while (gc->mark_overflow) {
        gc->mark_overflow = false;
        mark_list(gc, gc->young);
        if (gc->minor)
            continue;
        mark_list(gc, gc->objects);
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

/*
 * Frees the dead young objects and makes the others old. A minor collection
 * clears their marks and gives freed slots back at once; a major one leaves
 * both to the sweep of the old objects that follows.
 */
static void sweep_young(scheme_gc *gc)
{
    scheme__object *obj = gc->young;
    gc->young = NULL;
    while (obj != NULL) {
        scheme__object *next = obj->next;
        int c = obj->pool;
        if (obj->marked) {
            obj->old = true;
            if (gc->minor)
                obj->marked = false;
            if (c < 0) {
                obj->next = gc->objects;
                gc->objects = obj;
            }
        } else {
            release(gc, obj);
            if (c < 0) {
                free(obj);
            } else {
                obj->type = TYPE_FREE;
                if (gc->minor) {
                    obj->next = gc->free_slots[c];
                    gc->free_slots[c] = obj;
                }
            }
        }
        obj = next;
    }
}

static void sweep_old(scheme_gc *gc)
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

static void forget_remembered(scheme_gc *gc)
{
    for (size_t i = 0; i < gc->remembered_len; i++)
        gc->remembered[i]->remembered = false;
    gc->remembered_len = 0;
    gc->remembered_lost = false;
}

void scheme__gc_remember(scheme_gc *gc, scheme__object *obj)
{
    if (gc->remembered_len == gc->remembered_cap) {
        size_t cap = gc->remembered_cap > 0 ? gc->remembered_cap * 2 : 256;
        scheme__object **r = NULL;
        if (cap <= SIZE_MAX / sizeof(*r))
            r = realloc(gc->remembered, cap * sizeof(*r));
        if (r == NULL) {
            /* Left unremembered, so that the barrier tries again. */
            gc->remembered_lost = true;
            return;
        }
        gc->remembered = r;
        gc->remembered_cap = cap;
    }
    obj->remembered = true;
    gc->remembered[gc->remembered_len++] = obj;
}

/* Whether the old objects of a list refer to young ones unremembered. */
static void check_list(scheme_gc *gc, const scheme__object *list)
{
    for (const scheme__object *o = list; o != NULL; o = o->next) {
        if (o->old && !o->remembered)
            mark_children(gc, o);
    }
}

bool scheme__gc_check_barriers(scheme_gc *gc)
{
    gc->checking = true;
    gc->check_failed = false;
    check_list(gc, gc->objects);
    for (int c = 0; c < POOL_CLASSES; c++) {
        for (const pool_block *b = gc->blocks[c]; b != NULL; b = b->next) {
            for (size_t k = 0; k < b->slot_count; k++) {
                const scheme__object *o = slot_at(b, k);
                if (o->type != TYPE_FREE && o->old && !o->remembered)
                    mark_children(gc, o);
            }
        }
    }
    gc->checking = false;
    return !gc->check_failed || gc->remembered_lost;
}

scheme_gc *scheme_gc_new(void)
{
    scheme_gc *gc = calloc(1, sizeof(*gc));
    if (gc == NULL)
        return NULL;
    scheme__gc_set_nursery_size(gc, NURSERY_SIZE);
    gc->mark_stack_limit = SIZE_MAX;
    return gc;
}

static void free_list(scheme__object *obj)
{
    while (obj != NULL) {
        scheme__object *next = obj->next;
        /* Young objects in pools go with their blocks. */
        if (obj->pool < 0) {
            finalize(obj);
            free(obj);
        }
        obj = next;
    }
}

void scheme_gc_free(scheme_gc *gc)
{
    if (gc == NULL)
        return;
    free_list(gc->young);
    free_list(gc->objects);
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
    free(gc->remembered);
    free(gc->symbols.slots);
    free(gc);
}

/*
 * Grows the nursery when most young objects survived, since they would have
 * died later, and shrinks it again when few survived. Objects are counted
 * rather than bytes, so that one large survivor does not count as many.
 */
static void adapt_nursery(scheme_gc *gc, size_t young)
{
    size_t survived = gc->object_count - gc->old_count;
    size_t most = gc->base_nursery_size * MAX_NURSERY_GROWTH;
    if (survived > young / 2 && gc->nursery_size <= most / 2)
        gc->nursery_size *= 2;
    else if (survived < young / 8 && gc->nursery_size > gc->base_nursery_size)
        gc->nursery_size /= 2;
}

static void collect(scheme_gc *gc, bool minor)
{
    size_t young = gc->object_count - gc->old_count;
    gc->minor = minor;
    assert(!minor || scheme__gc_check_barriers(gc));
    mark(gc);
    /* Remembered objects may die in a major collection. */
    forget_remembered(gc);
    scheme__symbol_table_remove_unmarked(&gc->symbols, minor);
    sweep_young(gc);
    if (minor)
        adapt_nursery(gc, young);
    if (!minor) {
        sweep_old(gc);
        size_t least = gc->base_nursery_size * MIN_MAJOR_NURSERIES;
        gc->major_threshold = gc->allocated > least / 2 ? gc->allocated * 2
                                                        : least;
    }
    gc->minor = false;
    gc->young_bytes = 0;
    gc->old_bytes = gc->allocated;
    gc->old_count = gc->object_count;
}

void scheme_gc_collect(scheme_gc *gc)
{
    collect(gc, false);
}

void scheme__gc_collect_minor(scheme_gc *gc)
{
    collect(gc, !gc->remembered_lost);
}

/* Collects first if the size would overfill the nursery. */
static void make_room(scheme_gc *gc, size_t size)
{
    if (gc->young_bytes > gc->nursery_size
        || size > gc->nursery_size - gc->young_bytes)
        /* A large object counts as old already: it may well survive. */
        collect(gc, gc->old_bytes <= gc->major_threshold
                        && size <= gc->major_threshold - gc->old_bytes
                        && !gc->remembered_lost);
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
    gc->young_bytes += size;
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
    gc->young_bytes += size;
}

void scheme__gc_release(scheme_gc *gc, void *buffer, size_t size)
{
    assert(size <= gc->allocated);
    gc->allocated -= size;
    free(buffer);
}

static void init_header(scheme_gc *gc, scheme__object *obj,
                        scheme_type type, int c)
{
    assert(((uintptr_t)obj & 7) == 0);
    obj->next = gc->young;
    gc->young = obj;
    obj->type = (uint8_t)type;
    obj->marked = false;
    obj->immutable = false;
    obj->old = false;
    obj->remembered = false;
    obj->pool = (int8_t)c;
    gc->object_count++;
}

scheme__object *scheme__gc_allocate_quick(scheme_gc *gc, scheme_type type,
                                          size_t size)
{
    assert(size >= sizeof(scheme__object));
    int c = size_class(size);
    if (c < 0 || gc->free_slots[c] == NULL
        || gc->young_bytes > gc->nursery_size
        || size > gc->nursery_size - gc->young_bytes)
        return NULL;
    scheme__object *obj = gc->free_slots[c];
    gc->free_slots[c] = obj->next;
    gc->allocated += size;
    gc->young_bytes += size;
    init_header(gc, obj, type, c);
    return obj;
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
        gc->young_bytes += size;
    } else {
        obj = scheme__gc_malloc(gc, size);
        if (obj == NULL)
            return NULL;
    }
    init_header(gc, obj, type, c);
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

size_t scheme__gc_nursery_size(const scheme_gc *gc)
{
    return gc->nursery_size;
}

void scheme__gc_set_nursery_size(scheme_gc *gc, size_t bytes)
{
    gc->base_nursery_size = bytes;
    gc->nursery_size = bytes;
    gc->major_threshold = bytes * MIN_MAJOR_NURSERIES;
}
