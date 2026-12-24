#include "chainbuf.h"
#include "check.h"

#include <stdlib.h>

/* The period 251 is prime, so it never lines up with block boundaries. */
static uint8_t pattern(size_t i)
{
    return (uint8_t)(i * 7 % 251);
}

static bool matches_pattern(const uint8_t *data, size_t offset, size_t len)
{
    for (size_t i = 0; i < len; i++) {
        if (data[i] != pattern(offset + i))
            return false;
    }
    return true;
}

static void test_empty(void)
{
    chainbuf *b = chainbuf_new();
    CHECK(b != NULL);
    CHECK_EQ_INT(chainbuf_size(b), 0);

    CHECK(chainbuf_append(b, NULL, 0));
    CHECK_EQ_INT(chainbuf_size(b), 0);

    uint8_t dst[1];
    chainbuf_read(b, 0, 0, dst);

    chainbuf_free(b);
    chainbuf_free(NULL);
}

static void test_small(void)
{
    chainbuf *b = chainbuf_new();
    CHECK(chainbuf_append(b, (const uint8_t *)"hello", 5));
    CHECK(chainbuf_append_byte(b, ' '));
    CHECK(chainbuf_append(b, (const uint8_t *)"world", 5));
    CHECK_EQ_INT(chainbuf_size(b), 11);

    uint8_t dst[11];
    chainbuf_read(b, 0, 11, dst);
    CHECK_EQ_BYTES(dst, 11, "hello world");

    chainbuf_read(b, 6, 5, dst);
    CHECK_EQ_BYTES(dst, 5, "world");

    chainbuf_free(b);
}

/* Enough data for several blocks, so that reads cross block boundaries. */
enum { LARGE = 100000 };

static void check_ranges(const chainbuf *b)
{
    static uint8_t dst[LARGE];

    chainbuf_read(b, 0, LARGE, dst);
    CHECK(matches_pattern(dst, 0, LARGE));

    /* Ranges around the first block boundaries (1024, 3072, 7168). */
    static const size_t offsets[] = { 1000, 1023, 1024, 3000, 3071, 7100 };
    for (size_t i = 0; i < sizeof(offsets) / sizeof(offsets[0]); i++) {
        chainbuf_read(b, offsets[i], 100, dst);
        CHECK(matches_pattern(dst, offsets[i], 100));
    }

    /* A range spanning more than two blocks. */
    chainbuf_read(b, 500, 20000, dst);
    CHECK(matches_pattern(dst, 500, 20000));

    chainbuf_read(b, LARGE - 1, 1, dst);
    CHECK(matches_pattern(dst, LARGE - 1, 1));
}

static void test_byte_by_byte(void)
{
    chainbuf *b = chainbuf_new();
    bool ok = true;
    for (size_t i = 0; i < LARGE; i++)
        ok = ok && chainbuf_append_byte(b, pattern(i));
    CHECK(ok);
    CHECK_EQ_INT(chainbuf_size(b), LARGE);
    check_ranges(b);
    chainbuf_free(b);
}

static void test_single_large_append(void)
{
    uint8_t *src = malloc(LARGE);
    for (size_t i = 0; i < LARGE; i++)
        src[i] = pattern(i);

    chainbuf *b = chainbuf_new();
    CHECK(chainbuf_append(b, src, LARGE));
    CHECK_EQ_INT(chainbuf_size(b), LARGE);
    check_ranges(b);
    chainbuf_free(b);
    free(src);
}

static void test_uneven_chunks(void)
{
    uint8_t src[997];
    chainbuf *b = chainbuf_new();
    size_t total = 0;
    bool ok = true;
    while (total < LARGE) {
        size_t n = LARGE - total < sizeof(src) ? LARGE - total : sizeof(src);
        for (size_t i = 0; i < n; i++)
            src[i] = pattern(total + i);
        ok = ok && chainbuf_append(b, src, n);
        total += n;
    }
    CHECK(ok);
    CHECK_EQ_INT(chainbuf_size(b), LARGE);
    check_ranges(b);
    chainbuf_free(b);
}

int main(void)
{
    test_empty();
    test_small();
    test_byte_by_byte();
    test_single_large_append();
    test_uneven_chunks();
    return CHECK_DONE();
}
