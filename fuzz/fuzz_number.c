/*
 * Parses the input as a number, writes it and parses the text again; the
 * second text must equal the first.
 */
#include "gc.h"
#include "number_text.h"

#include <stdlib.h>
#include <string.h>

static const int radixes[] = { 10, 16, 2, 8 };

/* Writes z, malloc'd; NULL if it could not be written. */
static char *text_of(scheme_gc *gc, scheme_value z, int radix, size_t *len)
{
    char *text;
    return scheme_number_to_ascii(gc, z, radix, &text, len) == SCHEME_OK
               ? text
               : NULL;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    if (size == 0)
        return 0;
    int radix = radixes[data[0] % 4];
    scheme_gc *gc = scheme_gc_new();
    if (gc == NULL)
        return 0;
    scheme_value z = scheme_false();
    SCHEME_GC_PROTECT(gc, z);
    if (scheme_number_from_utf8(gc, data + 1, size - 1, radix, &z)
            == SCHEME_OK
        && !scheme_is_false(z)) {
        /* Inexact numbers are written in decimal only. */
        size_t len;
        char *text = text_of(gc, z, radix, &len);
        if (text == NULL)
            text = text_of(gc, z, 10, &len), radix = 10;
        if (text != NULL) {
            scheme_status s = scheme_number_from_utf8(
                gc, (const uint8_t *)text, len, radix, &z);
            if (s != SCHEME_OK && s != SCHEME_ERROR_OUT_OF_MEMORY)
                abort();
            if (s == SCHEME_OK) {
                if (scheme_is_false(z))
                    abort();
                size_t again_len;
                char *again = text_of(gc, z, radix, &again_len);
                if (again != NULL
                    && (again_len != len || memcmp(again, text, len) != 0))
                    abort();
                free(again);
            }
            free(text);
        }
    }
    SCHEME_GC_UNPROTECT(gc, z);
    scheme_gc_free(gc);
    return 0;
}
