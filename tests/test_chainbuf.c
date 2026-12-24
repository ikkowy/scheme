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
    CHECK_EQ_INT(chainbuf_capacity(b), 0);

    CHECK(chainbuf_append(b, NULL, 0));
    CHECK_EQ_INT(chainbuf_size(b), 0);
    CHECK_EQ_INT(chainbuf_capacity(b), 0);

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

    /* Ranges around the first block boundaries (1024, 3072, 7168), including
     * ones that end exactly on a boundary (924, 2972). */
    static const size_t offsets[] = {
        924, 1000, 1023, 1024, 2972, 3000, 3071, 7100,
    };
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
    CHECK(src != NULL);
    if (src == NULL)
        return;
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

static chainbuf *new_filled(size_t len)
{
    chainbuf *b = chainbuf_new();
    for (size_t i = 0; i < len; i++)
        chainbuf_append_byte(b, pattern(i));
    return b;
}

static void test_truncate(void)
{
    static uint8_t dst[LARGE];
    chainbuf *b = new_filled(LARGE);

    chainbuf_truncate(b, LARGE);
    CHECK_EQ_INT(chainbuf_size(b), LARGE);

    chainbuf_truncate(b, 5000);
    CHECK_EQ_INT(chainbuf_size(b), 5000);
    chainbuf_read(b, 0, 5000, dst);
    CHECK(matches_pattern(dst, 0, 5000));

    /* Appending after a truncate overwrites the stale bytes. */
    CHECK(chainbuf_append(b, (const uint8_t *)"xyz", 3));
    chainbuf_read(b, 4998, 5, dst);
    CHECK(matches_pattern(dst, 4998, 2));
    CHECK_EQ_BYTES(dst + 2, 3, "xyz");

    chainbuf_truncate(b, 0);
    CHECK_EQ_INT(chainbuf_size(b), 0);
    CHECK(chainbuf_append(b, (const uint8_t *)"again", 5));
    chainbuf_read(b, 0, 5, dst);
    CHECK_EQ_BYTES(dst, 5, "again");

    chainbuf_free(b);
}

static void test_capacity(void)
{
    chainbuf *b = new_filled(1);
    CHECK_EQ_INT(chainbuf_capacity(b), 1024);
    chainbuf_free(b);

    /* 100000 bytes need blocks 0-6, which end at 1024 * (2^7 - 1). */
    b = new_filled(LARGE);
    CHECK_EQ_INT(chainbuf_capacity(b), 130048);

    /* Offset 5000 lies in block 2; blocks 0-3 are kept. */
    chainbuf_truncate(b, 5000);
    CHECK_EQ_INT(chainbuf_capacity(b), 15360);

    chainbuf_truncate(b, 0);
    CHECK_EQ_INT(chainbuf_capacity(b), 3072);
    chainbuf_free(b);
}

/* Moving back and forth across a block boundary must not reallocate. */
static void test_boundary_oscillation(void)
{
    chainbuf *b = new_filled(1023);
    size_t capacity = 0;
    bool stable = true;
    for (int i = 0; i < 100; i++) {
        chainbuf_append(b, (const uint8_t *)"ab", 2);
        if (i == 0)
            capacity = chainbuf_capacity(b);
        stable = stable && chainbuf_capacity(b) == capacity;
        chainbuf_truncate(b, 1023);
    }
    CHECK(stable);
    CHECK_EQ_INT(capacity, 3072);
    chainbuf_free(b);
}

int main(void)
{
    test_empty();
    test_small();
    test_byte_by_byte();
    test_single_large_append();
    test_uneven_chunks();
    test_truncate();
    test_capacity();
    test_boundary_oscillation();
    return CHECK_DONE();
}
