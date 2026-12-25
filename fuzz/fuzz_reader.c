/*
 * Reads every datum of the input, writes it, reads the text back and
 * writes it again; both texts must be equal.
 */
#include "gc.h"
#include "printer.h"
#include "reader.h"
#include "str.h"

#include <stdlib.h>
#include <string.h>

enum { MAX_DATA = 200 };

/* The written text of datum, malloc'd; NULL if memory ran out. */
static uint8_t *written(scheme_gc *gc, scheme_value datum, size_t *len)
{
    scheme_value v[2] = { datum, scheme_false() };
    SCHEME_GC_PROTECT_ARRAY(gc, v);
    uint8_t *text = NULL;
    if (scheme_open_output_string(gc, &v[1]) == SCHEME_OK
        && scheme_write(gc, v[0], v[1], SCHEME_WRITE) == SCHEME_OK
        && scheme_get_output_string(gc, v[1], &v[1]) == SCHEME_OK) {
        *len = scheme_string_utf8_length(v[1]);
        text = malloc(*len + 1);
        if (text != NULL)
            scheme_string_to_utf8(v[1], text);
    }
    SCHEME_GC_UNPROTECT(gc, v);
    return text;
}

/* Reads the only datum of text and writes it again, which must agree. */
static void check_round_trip(scheme_gc *gc, const uint8_t *text, size_t len)
{
    scheme_value v[2] = { scheme_false(), scheme_false() };
    SCHEME_GC_PROTECT_ARRAY(gc, v);
    if (scheme_open_input_utf8(gc, text, len, &v[0]) != SCHEME_OK) {
        SCHEME_GC_UNPROTECT(gc, v);
        return;
    }
    scheme_status s = scheme_read(gc, v[0], NULL, &v[1], NULL);
    if (s == SCHEME_ERROR_OUT_OF_MEMORY) {
        SCHEME_GC_UNPROTECT(gc, v);
        return;
    }
    if (s != SCHEME_OK || scheme_is_eof(v[1]))
        abort();
    size_t again_len;
    uint8_t *again = written(gc, v[1], &again_len);
    if (again != NULL
        && (again_len != len || memcmp(again, text, len) != 0))
        abort();
    free(again);

    scheme_value rest;
    s = scheme_read(gc, v[0], NULL, &rest, NULL);
    if (s == SCHEME_OK && !scheme_is_eof(rest))
        abort();
    SCHEME_GC_UNPROTECT(gc, v);
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    scheme_gc *gc = scheme_gc_new();
    if (gc == NULL)
        return 0;
    scheme_value v[2] = { scheme_false(), scheme_false() };
    SCHEME_GC_PROTECT_ARRAY(gc, v);
    if (scheme_open_input_utf8(gc, data, size, &v[0]) == SCHEME_OK) {
        for (int i = 0; i < MAX_DATA; i++) {
            scheme_status s = scheme_read(gc, v[0], NULL, &v[1], NULL);
            if (s == SCHEME_ERROR_READ)
                continue;
            if (s != SCHEME_OK || scheme_is_eof(v[1]))
                break;
            size_t len;
            uint8_t *text = written(gc, v[1], &len);
            if (text != NULL)
                check_round_trip(gc, text, len);
            free(text);
        }
    }
    SCHEME_GC_UNPROTECT(gc, v);
    scheme_gc_free(gc);
    return 0;
}
