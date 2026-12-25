/*
 * Lexes the input fed at once and fed in chunks; both must give the same
 * tokens.
 */
#include "lexer.h"

#include <stdlib.h>
#include <string.h>

typedef struct {
    scheme_token_type type;
    scheme_lexer_position start;
    uintptr_t value;
    uint8_t *text;
    size_t text_len;
} token;

typedef struct {
    token *items;
    size_t count;
} token_list;

static uintptr_t value_of(const scheme_token *t)
{
    switch (t->type) {
    case SCHEME_TOKEN_BOOLEAN:
        return t->value.boolean;
    case SCHEME_TOKEN_CHARACTER:
        return t->value.character;
    case SCHEME_TOKEN_LABEL_DEF:
    case SCHEME_TOKEN_LABEL_REF:
        return t->value.label;
    case SCHEME_TOKEN_ERROR:
        return t->value.error;
    default:
        return 0;
    }
}

static void add(token_list *list, scheme_lexer *lx, const scheme_token *t)
{
    token *items = realloc(list->items, (list->count + 1) * sizeof(*items));
    if (items == NULL)
        abort();
    list->items = items;
    token *k = &items[list->count++];
    k->type = t->type;
    k->start = t->start;
    k->value = value_of(t);
    k->text_len = t->text_len;
    k->text = malloc(t->text_len + 1);
    if (k->text == NULL)
        abort();
    scheme_lexer_text(lx, t, k->text);
}

/* Lexes data fed in chunks of the given size; 0 feeds it at once. */
static token_list lex(const uint8_t *data, size_t size, size_t chunk)
{
    token_list list = { NULL, 0 };
    scheme_lexer *lx = scheme_lexer_new();
    if (lx == NULL)
        abort();
    size_t fed = 0;
    if (chunk == 0)
        chunk = size;
    /* Every token but the last covers at least one byte. */
    size_t budget = 2 * size + 16;
    for (;;) {
        scheme_token t = scheme_lexer_next(lx);
        if (t.type == SCHEME_TOKEN_INCOMPLETE) {
            if (fed < size) {
                size_t n = size - fed < chunk ? size - fed : chunk;
                if (!scheme_lexer_feed(lx, data + fed, n))
                    abort();
                fed += n;
            } else {
                scheme_lexer_finish(lx);
            }
            continue;
        }
        if (budget-- == 0)
            abort();
        add(&list, lx, &t);
        if (t.type == SCHEME_TOKEN_EOF)
            break;
    }
    scheme_lexer_free(lx);
    return list;
}

static void free_list(token_list *list)
{
    for (size_t i = 0; i < list->count; i++)
        free(list->items[i].text);
    free(list->items);
}

static bool same(const token *a, const token *b)
{
    return a->type == b->type && a->start.line == b->start.line
           && a->start.column == b->start.column && a->value == b->value
           && a->text_len == b->text_len
           && memcmp(a->text, b->text, a->text_len) == 0;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    if (size == 0)
        return 0;
    size_t chunk = 1 + data[0] % 8;
    data++;
    size--;
    token_list whole = lex(data, size, 0);
    token_list pieces = lex(data, size, chunk);
    if (whole.count != pieces.count)
        abort();
    for (size_t i = 0; i < whole.count; i++) {
        if (!same(&whole.items[i], &pieces.items[i]))
            abort();
    }
    free_list(&whole);
    free_list(&pieces);
    return 0;
}
