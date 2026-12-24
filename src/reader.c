#include "reader.h"

#include "bytevector.h"
#include "idmap.h"
#include "number_text.h"
#include "str.h"
#include "symbol.h"
#include "vector.h"

#include <stdlib.h>
#include <string.h>

struct scheme_source_map {
    idmap *positions;
    char *name;
};

/*
 * A list or vector is entered under its address, the car of a pair under
 * the address plus one; objects are aligned, so the keys do not collide.
 */
static uintptr_t start_key(scheme_value datum)
{
    return datum;
}

static uintptr_t car_key(scheme_value pair)
{
    return pair + 1;
}

static uintptr_t pack_position(scheme_lexer_position p)
{
    uint64_t line = p.line < UINT32_MAX ? p.line : UINT32_MAX;
    uint64_t column = p.column < UINT32_MAX ? p.column : UINT32_MAX;
    return (uintptr_t)(line << 32 | column);
}

static scheme_lexer_position unpack_position(uintptr_t v)
{
    scheme_lexer_position p = { (size_t)((uint64_t)v >> 32),
                                (size_t)(v & UINT32_MAX) };
    return p;
}

scheme_source_map *scheme_source_map_new(void)
{
    scheme_source_map *map = malloc(sizeof(*map));
    if (map == NULL)
        return NULL;
    map->positions = idmap_new();
    if (map->positions == NULL) {
        free(map);
        return NULL;
    }
    map->name = NULL;
    return map;
}

bool scheme_source_map_set_name(scheme_source_map *map, const char *name)
{
    char *copy = malloc(strlen(name) + 1);
    if (copy == NULL)
        return false;
    strcpy(copy, name);
    free(map->name);
    map->name = copy;
    return true;
}

const char *scheme_source_map_name(const scheme_source_map *map)
{
    return map->name;
}

void scheme_source_map_free(scheme_source_map *map)
{
    if (map == NULL)
        return;
    idmap_free(map->positions);
    free(map->name);
    free(map);
}

static bool find(const scheme_source_map *map, uintptr_t key,
                 scheme_lexer_position *out)
{
    uintptr_t v;
    if (!idmap_get(map->positions, key, &v))
        return false;
    *out = unpack_position(v);
    return true;
}

bool scheme_source_map_find(const scheme_source_map *map, scheme_value datum,
                            scheme_lexer_position *out)
{
    return scheme__is_object(datum) && find(map, start_key(datum), out);
}

bool scheme_source_map_find_car(const scheme_source_map *map,
                                scheme_value pair,
                                scheme_lexer_position *out)
{
    return scheme_is_pair(pair) && find(map, car_key(pair), out);
}

const char *scheme_read_error_message(const scheme_read_error *error)
{
    switch (error->kind) {
    case SCHEME_READ_ERROR_LEXICAL:
        return scheme_lexer_error_message(error->lexer_error);
    case SCHEME_READ_ERROR_UNEXPECTED_CLOSE:
        return "unexpected )";
    case SCHEME_READ_ERROR_UNEXPECTED_DOT:
        return "unexpected .";
    case SCHEME_READ_ERROR_DATUM_AFTER_DOT:
        return "only one datum may follow a dot";
    case SCHEME_READ_ERROR_UNEXPECTED_EOF:
        return "unexpected end of input";
    case SCHEME_READ_ERROR_INVALID_NUMBER:
        return "number without a value";
    case SCHEME_READ_ERROR_INVALID_BYTE:
        return "bytevector element is not a byte";
    case SCHEME_READ_ERROR_UNDEFINED_LABEL:
        return "undefined label";
    case SCHEME_READ_ERROR_DUPLICATE_LABEL:
        return "label defined twice";
    case SCHEME_READ_ERROR_LABEL_LOOP:
        return "label refers only to itself";
    }
    return "unknown error";
}

typedef enum {
    FRAME_LIST,
    FRAME_VECTOR,
    FRAME_BYTEVECTOR,
    FRAME_ABBREVIATION,
    FRAME_LABEL,
    FRAME_COMMENT
} frame_kind;

typedef enum { DOT_NONE, DOT_EXPECT_DATUM, DOT_EXPECT_CLOSE } dot_state;

/* An unfinished compound datum; its values live in reader.values. */
typedef struct {
    frame_kind kind;
    dot_state dot;
    size_t label;
    scheme_lexer_position start;
} frame;

/* Per frame: the first and the last pair of the elements, and a symbol. */
enum { HEAD, TAIL, SYMBOL, FRAME_VALUES };

typedef struct {
    size_t number;
    bool resolved;
} label;

/* Per label: the placeholder for references, and the datum. */
enum { PLACEHOLDER, VALUE, LABEL_VALUES };

typedef struct {
    scheme_gc *gc;
    scheme_value port;
    scheme_lexer *lexer;
    scheme_read_error *error;
    idmap *positions;

    frame *frames;
    size_t depth;
    size_t frame_cap;
    scheme_value *values;
    scheme__gc_root frame_root;

    label *labels;
    size_t label_count;
    size_t label_cap;
    scheme_value *label_values;
    scheme__gc_root label_root;
    /* Label numbers plus one, and placeholders, to label indices. */
    idmap *label_index;
    idmap *placeholders;
} reader;

static scheme_status status_of(bool ok)
{
    return ok ? SCHEME_OK : SCHEME_ERROR_OUT_OF_MEMORY;
}

static scheme_status fail(reader *r, scheme_read_error_kind kind,
                          scheme_lexer_position position)
{
    if (r->error != NULL) {
        r->error->kind = kind;
        r->error->position = position;
        r->error->lexer_error = SCHEME_LEXER_ERROR_INVALID_TOKEN;
    }
    return SCHEME_ERROR_READ;
}

static scheme_status record(reader *r, uintptr_t key,
                            scheme_lexer_position position)
{
    if (r->positions == NULL
        || idmap_put(r->positions, key, pack_position(position)))
        return SCHEME_OK;
    return SCHEME_ERROR_OUT_OF_MEMORY;
}

/*
 * Doubles the capacity of a C array and of the values that go with it,
 * keeping the root over the values current.
 */
static bool grow(void **items, size_t item_size, scheme_value **values,
                 size_t values_per_item, size_t *cap, scheme__gc_root *root)
{
    size_t n = *cap != 0 ? *cap * 2 : 16;
    if (n > SIZE_MAX / item_size
        || n > SIZE_MAX / (values_per_item * sizeof(scheme_value)))
        return false;
    void *p = realloc(*items, n * item_size);
    if (p == NULL)
        return false;
    *items = p;
    scheme_value *v = realloc(*values, n * values_per_item * sizeof(**values));
    if (v == NULL)
        return false;
    *values = v;
    root->values = v;
    *cap = n;
    return true;
}

static frame *top(reader *r)
{
    return &r->frames[r->depth - 1];
}

static scheme_value *top_values(reader *r)
{
    return &r->values[(r->depth - 1) * FRAME_VALUES];
}

static scheme_status push(reader *r, frame_kind kind,
                          scheme_lexer_position start)
{
    if (r->depth == r->frame_cap
        && !grow((void **)&r->frames, sizeof(frame), &r->values,
                 FRAME_VALUES, &r->frame_cap, &r->frame_root))
        return SCHEME_ERROR_OUT_OF_MEMORY;
    frame *f = &r->frames[r->depth];
    f->kind = kind;
    f->dot = DOT_NONE;
    f->label = 0;
    f->start = start;
    scheme_value *v = &r->values[r->depth * FRAME_VALUES];
    v[HEAD] = v[TAIL] = scheme_empty_list();
    v[SYMBOL] = scheme_false();
    r->depth++;
    r->frame_root.count = r->depth * FRAME_VALUES;
    return SCHEME_OK;
}

static void pop(reader *r)
{
    r->depth--;
    r->frame_root.count = r->depth * FRAME_VALUES;
}

static scheme_status push_abbreviation(reader *r, const char *name,
                                       scheme_lexer_position start)
{
    scheme_status s = push(r, FRAME_ABBREVIATION, start);
    if (s != SCHEME_OK)
        return s;
    return status_of(scheme_intern_utf8(r->gc, (const uint8_t *)name,
                                        strlen(name),
                                        &top_values(r)[SYMBOL]));
}

static scheme_status define_label(reader *r, const scheme_token *tok)
{
    uintptr_t index;
    if (idmap_get(r->label_index, tok->value.label + 1, &index))
        return fail(r, SCHEME_READ_ERROR_DUPLICATE_LABEL, tok->start);
    if (r->label_count == r->label_cap
        && !grow((void **)&r->labels, sizeof(label), &r->label_values,
                 LABEL_VALUES, &r->label_cap, &r->label_root))
        return SCHEME_ERROR_OUT_OF_MEMORY;

    /* A fresh pair stands for the datum until it is complete. */
    size_t i = r->label_count;
    scheme_value *v = &r->label_values[i * LABEL_VALUES];
    v[PLACEHOLDER] = v[VALUE] = scheme_false();
    r->label_count++;
    r->label_root.count = r->label_count * LABEL_VALUES;
    r->labels[i].number = tok->value.label;
    r->labels[i].resolved = false;
    if (!scheme_make_pair(r->gc, scheme_false(), scheme_false(),
                          &v[PLACEHOLDER])
        || !idmap_put(r->label_index, tok->value.label + 1, i)
        || !idmap_put(r->placeholders, v[PLACEHOLDER], i))
        return SCHEME_ERROR_OUT_OF_MEMORY;

    scheme_status s = push(r, FRAME_LABEL, tok->start);
    if (s == SCHEME_OK)
        top(r)->label = i;
    return s;
}

static scheme_status refer_to_label(reader *r, const scheme_token *tok,
                                    scheme_value *out)
{
    uintptr_t i;
    if (!idmap_get(r->label_index, tok->value.label + 1, &i))
        return fail(r, SCHEME_READ_ERROR_UNDEFINED_LABEL, tok->start);
    const scheme_value *v = &r->label_values[i * LABEL_VALUES];
    *out = r->labels[i].resolved ? v[VALUE] : v[PLACEHOLDER];
    return SCHEME_OK;
}

static bool is_compound(scheme_value v)
{
    return scheme_is_pair(v) || scheme_is_vector(v);
}

/*
 * Replaces the placeholder in *slot, if it holds one. A placeholder is
 * only referred to inside the datum of its label, which is then a list or
 * vector, so the replacement is never a placeholder itself.
 */
static void patch_slot(reader *r, scheme_value *slot)
{
    uintptr_t i;
    if (scheme_is_pair(*slot) && idmap_get(r->placeholders, *slot, &i))
        *slot = r->label_values[i * LABEL_VALUES + VALUE];
}

/* Objects still to be patched, each visited once. */
typedef struct {
    scheme_value *items;
    size_t depth;
    size_t cap;
    idmap *visited;
} walk;

static bool visit(walk *w, scheme_value v)
{
    uintptr_t seen;
    if (!is_compound(v) || idmap_get(w->visited, v, &seen))
        return true;
    if (!idmap_put(w->visited, v, 1))
        return false;
    if (w->depth == w->cap) {
        size_t n = w->cap != 0 ? w->cap * 2 : 64;
        scheme_value *items = realloc(w->items, n * sizeof(*items));
        if (items == NULL)
            return false;
        w->items = items;
        w->cap = n;
    }
    w->items[w->depth++] = v;
    return true;
}

/* Replaces all placeholders in datum, which may contain cycles. */
static scheme_status patch(reader *r, scheme_value datum)
{
    walk w = { NULL, 0, 0, idmap_new() };
    bool ok = w.visited != NULL && visit(&w, datum);
    while (ok && w.depth > 0) {
        scheme_value v = w.items[--w.depth];
        if (scheme_is_pair(v)) {
            scheme__pair *p = scheme__pair_of(v);
            patch_slot(r, &p->car);
            patch_slot(r, &p->cdr);
            ok = visit(&w, p->car) && visit(&w, p->cdr);
        } else {
            scheme__vector *vec = scheme__vector_of(v);
            for (size_t k = 0; ok && k < vec->length; k++) {
                patch_slot(r, &vec->elements[k]);
                ok = visit(&w, vec->elements[k]);
            }
        }
    }
    free(w.items);
    idmap_free(w.visited);
    return status_of(ok);
}

/* Copies the text of a token; the caller frees it. */
static scheme_status token_text(reader *r, const scheme_token *tok,
                                uint8_t **out)
{
    uint8_t *text = malloc(tok->text_len + 1);
    if (text == NULL)
        return SCHEME_ERROR_OUT_OF_MEMORY;
    scheme_lexer_text(r->lexer, tok, text);
    *out = text;
    return SCHEME_OK;
}

static scheme_status atom(reader *r, const scheme_token *tok,
                          scheme_value *out)
{
    uint8_t *text;
    scheme_status s = token_text(r, tok, &text);
    if (s != SCHEME_OK)
        return s;
    switch (tok->type) {
    case SCHEME_TOKEN_NUMBER:
        s = scheme_number_from_utf8(r->gc, text, tok->text_len, 10, out);
        if (s == SCHEME_OK && scheme_is_false(*out))
            s = fail(r, SCHEME_READ_ERROR_INVALID_NUMBER, tok->start);
        break;
    case SCHEME_TOKEN_STRING:
        s = status_of(
            scheme_make_string_utf8(r->gc, text, tok->text_len, out));
        break;
    default:
        s = status_of(scheme_intern_utf8(r->gc, text, tok->text_len, out));
        break;
    }
    free(text);
    return s;
}

/* Appends datum to the elements of the frame on top. */
static scheme_status append(reader *r, scheme_value datum,
                            scheme_lexer_position position)
{
    scheme_value pair;
    if (!scheme_make_pair(r->gc, datum, scheme_empty_list(), &pair))
        return SCHEME_ERROR_OUT_OF_MEMORY;
    scheme_value *v = top_values(r);
    if (scheme_is_empty_list(v[HEAD]))
        v[HEAD] = pair;
    else
        scheme_set_cdr(r->gc, v[TAIL], pair);
    v[TAIL] = pair;
    return record(r, car_key(pair), position);
}

static size_t list_length(scheme_value list)
{
    size_t n = 0;
    for (; scheme_is_pair(list); list = scheme_cdr(list))
        n++;
    return n;
}

/* Finishes the list, vector or bytevector on top at a closing paren. */
static scheme_status close_frame(reader *r, const scheme_token *tok,
                                 scheme_value *out,
                                 scheme_lexer_position *position)
{
    if (r->depth == 0)
        return fail(r, SCHEME_READ_ERROR_UNEXPECTED_CLOSE, tok->start);
    frame *f = top(r);
    if (f->kind == FRAME_ABBREVIATION || f->kind == FRAME_LABEL
        || f->kind == FRAME_COMMENT || f->dot == DOT_EXPECT_DATUM)
        return fail(r, SCHEME_READ_ERROR_UNEXPECTED_CLOSE, tok->start);

    scheme_value head = top_values(r)[HEAD];
    size_t n = list_length(head);
    scheme_value datum = head;
    if (f->kind == FRAME_VECTOR) {
        if (!scheme_make_vector(r->gc, n, scheme_false(), &datum))
            return SCHEME_ERROR_OUT_OF_MEMORY;
        head = top_values(r)[HEAD];
        for (size_t i = 0; i < n; i++, head = scheme_cdr(head))
            scheme_vector_set(r->gc, datum, i, scheme_car(head));
    } else if (f->kind == FRAME_BYTEVECTOR) {
        if (!scheme_make_bytevector(r->gc, n, 0, &datum))
            return SCHEME_ERROR_OUT_OF_MEMORY;
        head = top_values(r)[HEAD];
        for (size_t i = 0; i < n; i++, head = scheme_cdr(head))
            scheme_bytevector_u8_set(
                datum, i, (uint8_t)scheme_fixnum_value(scheme_car(head)));
    }
    if (scheme__is_object(datum)) {
        scheme_status s = record(r, start_key(datum), f->start);
        if (s != SCHEME_OK)
            return s;
    }
    *position = f->start;
    *out = datum;
    pop(r);
    return SCHEME_OK;
}

static scheme_status dot(reader *r, const scheme_token *tok)
{
    if (r->depth == 0 || top(r)->kind != FRAME_LIST
        || top(r)->dot != DOT_NONE
        || scheme_is_empty_list(top_values(r)[HEAD]))
        return fail(r, SCHEME_READ_ERROR_UNEXPECTED_DOT, tok->start);
    top(r)->dot = DOT_EXPECT_DATUM;
    return SCHEME_OK;
}

static bool is_byte(scheme_value v)
{
    return scheme_is_fixnum(v) && scheme_fixnum_value(v) >= 0
           && scheme_fixnum_value(v) <= 255;
}

/*
 * Hands a complete datum to the frames waiting for it. *done is set when
 * it completes the datum being read.
 */
static scheme_status deliver(reader *r, scheme_value datum,
                             scheme_lexer_position position, bool *done,
                             scheme_value *out)
{
    *done = false;
    for (;;) {
        if (r->depth == 0) {
            *done = true;
            *out = datum;
            return SCHEME_OK;
        }
        frame *f = top(r);
        scheme_value *v = top_values(r);
        switch (f->kind) {
        case FRAME_LIST:
        case FRAME_VECTOR:
        case FRAME_BYTEVECTOR:
            if (f->dot == DOT_EXPECT_DATUM) {
                scheme_set_cdr(r->gc, v[TAIL], datum);
                f->dot = DOT_EXPECT_CLOSE;
                return SCHEME_OK;
            }
            if (f->dot == DOT_EXPECT_CLOSE)
                return fail(r, SCHEME_READ_ERROR_DATUM_AFTER_DOT, position);
            if (f->kind == FRAME_BYTEVECTOR && !is_byte(datum))
                return fail(r, SCHEME_READ_ERROR_INVALID_BYTE, position);
            return append(r, datum, position);
        case FRAME_ABBREVIATION: {
            /* (symbol datum), positioned at the abbreviation. */
            scheme_value rest, list;
            if (!scheme_make_pair(r->gc, datum, scheme_empty_list(), &rest))
                return SCHEME_ERROR_OUT_OF_MEMORY;
            scheme_status s = record(r, car_key(rest), position);
            if (s != SCHEME_OK)
                return s;
            if (!scheme_make_pair(r->gc, v[SYMBOL], rest, &list))
                return SCHEME_ERROR_OUT_OF_MEMORY;
            s = record(r, car_key(list), f->start);
            if (s == SCHEME_OK)
                s = record(r, start_key(list), f->start);
            if (s != SCHEME_OK)
                return s;
            datum = list;
            position = f->start;
            pop(r);
            break;
        }
        case FRAME_LABEL: {
            scheme_value *lv = &r->label_values[f->label * LABEL_VALUES];
            if (scheme_is_eq(datum, lv[PLACEHOLDER]))
                return fail(r, SCHEME_READ_ERROR_LABEL_LOOP, f->start);
            lv[VALUE] = datum;
            r->labels[f->label].resolved = true;
            position = f->start;
            pop(r);
            break;
        }
        case FRAME_COMMENT:
            pop(r);
            return SCHEME_OK;
        }
    }
}

/* Reads tokens until a datum or the end of input is complete. */
static scheme_status read_datum(reader *r, scheme_value *out)
{
    for (;;) {
        scheme_token tok;
        scheme_status s = scheme__port_next_token(r->gc, r->port, &tok);
        if (s != SCHEME_OK)
            return s;
        scheme_value datum = scheme_false();
        scheme_lexer_position position = tok.start;
        bool complete = false;
        switch (tok.type) {
        case SCHEME_TOKEN_LPAREN:
            s = push(r, FRAME_LIST, tok.start);
            break;
        case SCHEME_TOKEN_VECTOR_START:
            s = push(r, FRAME_VECTOR, tok.start);
            break;
        case SCHEME_TOKEN_BYTEVECTOR_START:
            s = push(r, FRAME_BYTEVECTOR, tok.start);
            break;
        case SCHEME_TOKEN_QUOTE:
            s = push_abbreviation(r, "quote", tok.start);
            break;
        case SCHEME_TOKEN_QUASIQUOTE:
            s = push_abbreviation(r, "quasiquote", tok.start);
            break;
        case SCHEME_TOKEN_UNQUOTE:
            s = push_abbreviation(r, "unquote", tok.start);
            break;
        case SCHEME_TOKEN_UNQUOTE_SPLICING:
            s = push_abbreviation(r, "unquote-splicing", tok.start);
            break;
        case SCHEME_TOKEN_DATUM_COMMENT:
            s = push(r, FRAME_COMMENT, tok.start);
            break;
        case SCHEME_TOKEN_LABEL_DEF:
            s = define_label(r, &tok);
            break;
        case SCHEME_TOKEN_LABEL_REF:
            s = refer_to_label(r, &tok, &datum);
            complete = true;
            break;
        case SCHEME_TOKEN_RPAREN:
            s = close_frame(r, &tok, &datum, &position);
            complete = true;
            break;
        case SCHEME_TOKEN_DOT:
            s = dot(r, &tok);
            break;
        case SCHEME_TOKEN_BOOLEAN:
            datum = scheme_make_boolean(tok.value.boolean);
            complete = true;
            break;
        case SCHEME_TOKEN_CHARACTER:
            datum = scheme_make_char(tok.value.character);
            complete = true;
            break;
        case SCHEME_TOKEN_NUMBER:
        case SCHEME_TOKEN_STRING:
        case SCHEME_TOKEN_IDENTIFIER:
            s = atom(r, &tok, &datum);
            complete = true;
            break;
        case SCHEME_TOKEN_EOF:
            if (r->depth > 0)
                return fail(r, SCHEME_READ_ERROR_UNEXPECTED_EOF,
                            top(r)->start);
            *out = scheme_eof();
            return SCHEME_OK;
        case SCHEME_TOKEN_ERROR:
            if (tok.value.error == SCHEME_LEXER_ERROR_OUT_OF_MEMORY)
                return SCHEME_ERROR_OUT_OF_MEMORY;
            s = fail(r, SCHEME_READ_ERROR_LEXICAL, tok.start);
            if (r->error != NULL)
                r->error->lexer_error = tok.value.error;
            return s;
        case SCHEME_TOKEN_INCOMPLETE:
            assert(!"the port feeds the lexer until a token is complete");
            return SCHEME_ERROR_READ;
        }
        if (s != SCHEME_OK)
            return s;
        if (complete) {
            bool done;
            s = deliver(r, datum, position, &done, out);
            if (s != SCHEME_OK || done)
                return s;
        }
    }
}

/* Moves the positions of a successful read into the caller's map. */
static scheme_status merge_positions(reader *r, scheme_source_map *map)
{
    size_t i = 0;
    uintptr_t key, value;
    while (idmap_next(r->positions, &i, &key, &value)) {
        if (!idmap_put(map->positions, key, value))
            return SCHEME_ERROR_OUT_OF_MEMORY;
    }
    return SCHEME_OK;
}

scheme_status scheme_read(scheme_gc *gc, scheme_value port,
                          scheme_source_map *map, scheme_value *out,
                          scheme_read_error *error)
{
    reader r = { 0 };
    r.gc = gc;
    r.port = port;
    r.error = error;
    scheme_status s = scheme__port_begin_read(port, &r.lexer);
    if (s != SCHEME_OK)
        return s;

    SCHEME_GC_PROTECT(gc, port);
    r.frame_root = (scheme__gc_root){ NULL, 0, NULL };
    r.label_root = (scheme__gc_root){ NULL, 0, NULL };
    scheme__gc_push_root(gc, &r.frame_root);
    scheme__gc_push_root(gc, &r.label_root);
    r.label_index = idmap_new();
    r.placeholders = idmap_new();
    if (map != NULL)
        r.positions = idmap_new();
    if (r.label_index == NULL || r.placeholders == NULL
        || (map != NULL && r.positions == NULL))
        s = SCHEME_ERROR_OUT_OF_MEMORY;

    scheme_value datum = scheme_false();
    SCHEME_GC_PROTECT(gc, datum);
    if (s == SCHEME_OK)
        s = read_datum(&r, &datum);
    if (s == SCHEME_OK && r.label_count > 0)
        s = patch(&r, datum);
    if (s == SCHEME_OK && map != NULL)
        s = merge_positions(&r, map);
    if (s == SCHEME_OK)
        *out = datum;
    SCHEME_GC_UNPROTECT(gc, datum);

    scheme__port_end_read(port);
    idmap_free(r.positions);
    idmap_free(r.placeholders);
    idmap_free(r.label_index);
    scheme__gc_pop_root(gc, &r.label_root);
    scheme__gc_pop_root(gc, &r.frame_root);
    SCHEME_GC_UNPROTECT(gc, port);
    free(r.frames);
    free(r.values);
    free(r.labels);
    free(r.label_values);
    return s;
}
